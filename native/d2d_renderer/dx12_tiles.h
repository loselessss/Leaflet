// Included after the retained scene and tile-plan definitions.
struct Dx12TileApi {
    using Open = void* (*)(const std::uint8_t*, std::size_t, UINT32, UINT32, DWORD, LONG);
    using OpenCached = void* (*)(const std::uint8_t*, std::size_t, UINT32, UINT32, DWORD, LONG,
                                 const wchar_t*, std::size_t, std::uint64_t);
    using Render = std::int32_t (*)(void*, float, float, float, std::uint32_t, HANDLE);
    using Close = void (*)(void*);
    using Probe = int (*)(DWORD, LONG);
    using RasterCached = int (*)(const wchar_t*, std::size_t, std::uint64_t,
                                 const std::uint8_t*, std::size_t, DWORD, LONG);
    using LoadRaster = int (*)(const wchar_t*, std::size_t, std::uint64_t,
                              const std::uint8_t*, std::size_t, DWORD, LONG, UINT32, UINT32, HANDLE);
    using StoreRaster = void (*)(const wchar_t*, std::size_t, std::uint64_t,
                                const std::uint8_t*, std::size_t, UINT32, UINT32, const BYTE*, UINT32);
    HMODULE library = nullptr;
    Open open = nullptr;
    OpenCached open_cached = nullptr;
    Render render = nullptr;
    Close close = nullptr;
    Probe probe = nullptr;
    Probe prepare_device = nullptr;
    RasterCached raster_cached = nullptr;
    LoadRaster load_raster = nullptr;
    StoreRaster store_raster = nullptr;

    Dx12TileApi() noexcept {
        HMODULE here = nullptr;
        wchar_t path[MAX_PATH]{};
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    reinterpret_cast<LPCWSTR>(&tile_backend_policy), &here)) return;
        const auto length = GetModuleFileNameW(here, path, MAX_PATH);
        if (!length || length == MAX_PATH) return;
        auto* slash = std::wcsrchr(path, L'\\');
        constexpr wchar_t name[] = L"leaflet_dx12_experiment.dll";
        if (!slash || static_cast<std::size_t>(path + MAX_PATH - slash - 1) < std::size(name)) return;
        std::copy(std::begin(name), std::end(name), slash + 1);
        library = LoadLibraryExW(path, nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!library) return;
        // Resolve optional exports without requiring the experimental DLL at startup.
        const auto bind = [&](auto& function, const char* symbol) {
            const auto address = GetProcAddress(library, symbol);
            static_assert(sizeof(address) == sizeof(function), "Unexpected Windows ABI");
            std::memcpy(&function, &address, sizeof(address));
        };
        bind(open, "leaflet_dx12_tile_open");
        bind(open_cached, "leaflet_dx12_tile_open_cached");
        bind(render, "leaflet_dx12_tile_render_shared");
        bind(close, "leaflet_dx12_close");
        bind(probe, "leaflet_dx12_probe_storage_adapter");
        bind(prepare_device, "leaflet_dx12_prepare_tile_device");
        bind(raster_cached, "leaflet_dx12_raster_cached");
        bind(load_raster, "leaflet_dx12_load_raster");
        bind(store_raster, "leaflet_dx12_store_raster");
    }
    ~Dx12TileApi() { if (library) FreeLibrary(library); }
    bool available() const noexcept { return open && render && close; }
};

const Dx12TileApi& dx12_tile_api() noexcept {
    // Sharp queues are detached and may still be unwinding at process exit.
    static const auto* api = new (std::nothrow) Dx12TileApi();
    static const Dx12TileApi unavailable;
    return api ? *api : unavailable;
}

bool dx12_backend_available() noexcept {
    return tile_backend_policy() != TileBackendPolicy::d2d && dx12_tile_api().available();
}

bool prepare_dx12_device(Surface& surface) noexcept {
    if (!surface.hardware_accelerated() || !dx12_backend_available()) return false;
    const auto prepare = dx12_tile_api().prepare_device;
    LUID adapter{};
    return prepare && surface.adapter_luid(adapter) && prepare(adapter.LowPart, adapter.HighPart);
}

constexpr unsigned TILE_D2D = 1;
constexpr unsigned TILE_DX12 = 2;
constexpr std::size_t DX12_MIN_FILLS = 64;
constexpr std::size_t DX12_FLAT_PATH_FILLS = 512;

struct Dx12Pass {
    std::size_t first = 0, end = 0;
    bool empty() const noexcept { return first == end; }
};

bool dx12_experimental_paint() noexcept {
    static const bool enabled = [] {
        wchar_t value[2]{};
        return GetEnvironmentVariableW(L"LEAFLET_DX12_EXPERIMENTAL_PAINT", value, 2) == 1 &&
            value[0] == L'1';
    }();
    return enabled;
}

bool dx12_experimental_command(const SpdfD2DSceneCommand& c) noexcept {
    return c.type == SPDF_D2D_SCENE_LINEAR_GRADIENT || c.type == SPDF_D2D_SCENE_RADIAL_GRADIENT ||
        c.type == SPDF_D2D_SCENE_COMPOSITE_MASK_BEGIN || c.type == SPDF_D2D_SCENE_COMPOSITE_MASK_END ||
        (c.type == SPDF_D2D_SCENE_COMPOSITE_PUSH && c.uint_values[0] != 0);
}

bool dx12_supports(const SceneCommand& item, bool experimental) noexcept {
    const auto& c = item.command;
    switch (c.type) {
    case SPDF_D2D_SCENE_PATH_FILL:
    case SPDF_D2D_SCENE_CLIP_GROUP_PUSH:
        return static_cast<bool>(item.tile_path);
    case SPDF_D2D_SCENE_COMPOSITE_PUSH:
        // Bit 0 is knockout, which the DX12 shader does not implement.
        return (c.uint_values[0] == 0 && (c.uint_values[1] & ~2U) == 0) ||
            (experimental && c.uint_values[1] == 0 && c.uint_values[0] <= 11);
    case SPDF_D2D_SCENE_LINEAR_GRADIENT:
    case SPDF_D2D_SCENE_RADIAL_GRADIENT:
        return experimental && item.tile_path && !item.stops.empty();
    case SPDF_D2D_SCENE_COMPOSITE_MASK_BEGIN:
    case SPDF_D2D_SCENE_COMPOSITE_MASK_END:
        return experimental;
    case SPDF_D2D_SCENE_RECT_CLIP_PUSH:
        return !(c.flags & SPDF_D2D_SCENE_HAS_TRANSFORM) ||
            (c.transform.m12 == 0 && c.transform.m21 == 0);
    case SPDF_D2D_SCENE_FILL_RECT:
    case SPDF_D2D_SCENE_COMPOSITE_POP:
    case SPDF_D2D_SCENE_CLIP_GROUP_POP:
    case SPDF_D2D_SCENE_RECT_CLIP_POP:
        return true;
    default:
        return false;
    }
}

Dx12Pass plan_dx12_pass(const Scene& scene, const TilePlan& plan, TileBackendPolicy policy) noexcept {
    Dx12Pass best;
    const bool experimental = policy == TileBackendPolicy::prefer_dx12 && dx12_experimental_paint();
    std::size_t run_start = 0, unit_start = 0, depth = 0, best_score = 0;
    std::size_t unit_fills = 0, unit_paths = 0, unit_scopes = 0, unit_segments = 0;
    std::size_t fills = 0, paths = 0, scopes = 0, segments = 0;
    bool supported = true;
    for (std::size_t i = 0; i < plan.commands.size(); ++i) {
        const auto index = plan.commands[i];
        const auto& item = scene.data->commands[index];
        const auto type = item.command.type;
        supported = supported && dx12_supports(item, experimental);
        if (type == SPDF_D2D_SCENE_PATH_FILL || (type == SPDF_D2D_SCENE_FILL_RECT && index != 0) ||
                (experimental && (type == SPDF_D2D_SCENE_LINEAR_GRADIENT ||
                    type == SPDF_D2D_SCENE_RADIAL_GRADIENT))) ++unit_fills;
        if (type == SPDF_D2D_SCENE_PATH_FILL && item.tile_path) {
            ++unit_paths;
            unit_segments += item.tile_path->size();
        }
        if ((type == SPDF_D2D_SCENE_CLIP_GROUP_PUSH || type == SPDF_D2D_SCENE_COMPOSITE_PUSH) &&
                !(scene.replay->replay_roles[index] & (Scene::SimpleOpen | Scene::Noop))) ++unit_scopes;
        if (tile_scope_close(type)) {
            ++depth;
            supported = supported && depth <= 16;
        } else if (tile_scope_end(type)) {
            --depth; // compile_tile_plan validated the stack.
        }
        if (depth) continue;

        // Only replace complete top-level draws or scopes. The resulting
        // premultiplied image can be put back with one ordered source-over.
        if (!supported || i + 1 - run_start > 65536) {
            run_start = supported && i + 1 - unit_start <= 65536 ? unit_start : i + 1;
            fills = paths = scopes = segments = 0;
        }
        if (run_start <= i) {
            fills += unit_fills;
            paths += unit_paths;
            scopes += unit_scopes;
            segments += unit_segments;
            const bool expensive = fills >= DX12_MIN_FILLS &&
                (scopes >= 24 || (paths >= DX12_FLAT_PATH_FILLS && segments >= 8192));
            const auto score = policy == TileBackendPolicy::automatic ? fills + 8 * scopes : fills;
            const bool eligible = policy == TileBackendPolicy::automatic ? expensive
                : fills >= (policy == TileBackendPolicy::draw_calls ? DX12_MIN_FILLS : 1);
            if (eligible &&
                    (score > best_score || (score == best_score && best.first == run_start))) {
                best = {run_start, i + 1};
                best_score = score;
            }
        }
        unit_fills = unit_paths = unit_scopes = unit_segments = 0;
        unit_start = i + 1;
        supported = true;
    }
    if (best.first || best.end != plan.commands.size()) {
        if (scene.needs_backdrop_recovery) return {};
        for (auto i = best.first; experimental && i < best.end; ++i)
            if (dx12_experimental_command(scene.data->commands[plan.commands[i]].command)) return {};
    }
    return best;
}

bool dx12_transform_supported(const SpdfD2DTransform& transform, float dpi,
                              TileBackendPolicy policy) noexcept {
    const auto scale = transform.m11 * dpi / 96;
    const auto max_scale = policy == TileBackendPolicy::automatic ? 3.f : 64.f;
    return transform.m12 == 0 && transform.m21 == 0 && transform.m11 == transform.m22 &&
        scale >= .01f && scale <= max_scale;
}

class Dx12TileRenderer {
public:
    ~Dx12TileRenderer() { reset(); }
    Dx12TileRenderer() = default;
    Dx12TileRenderer(const Dx12TileRenderer&) = delete;
    Dx12TileRenderer& operator=(const Dx12TileRenderer&) = delete;

    HRESULT draw(Surface& surface, const Scene& scene, const TilePlan& plan, const Dx12Pass& pass,
                 const SpdfD2DTransform& local, float dpi, UINT32 width, UINT32 height,
                 ID2D1Bitmap1** bitmap) noexcept {
        if (unavailable_) return S_FALSE;
        const auto& api = dx12_tile_api();
        const auto scale = local.m11 * dpi / 96;
        const auto left = -local.dx / local.m11;
        const auto top = -local.dy / local.m22;
        // Fully covered paper is the clear color. Leaving it in the command
        // list makes every DX12 bin active, even where there is no page ink.
        const auto& paper = scene.data->commands.front().command;
        const bool opaque_paper = pass.first == 0 && pass.end > 1 && plan.commands.front() == 0 &&
            paper.type == SPDF_D2D_SCENE_FILL_RECT && paper.flags == 0 &&
            paper.uint_values[0] == 0xffffffff && paper.values[0] <= left &&
            paper.values[1] <= top && paper.values[2] >= left + width / scale &&
            paper.values[3] >= top + height / scale;
        try {
            const auto first = plan.commands.begin() + pass.first;
            const auto end = plan.commands.begin() + pass.end;
            if (!handle_ || width != width_ || height != height_ || opaque_paper_ != opaque_paper ||
                    !std::equal(first, end, commands_.begin(), commands_.end())) {
                reset();
                LUID luid{};
                if (!surface.adapter_luid(luid)) return S_FALSE;
                auto bytes = encode(scene, plan, pass.first + (opaque_paper ? 1 : 0), pass.end);
                if (bytes.empty()) return S_FALSE;
                const auto& cache = scene.scratch_cache;
                handle_ = cache && api.open_cached
                    ? api.open_cached(bytes.data(), bytes.size(), width, height, luid.LowPart, luid.HighPart,
                        cache->root.c_str(), cache->root.size(), cache->budget)
                    : api.open(bytes.data(), bytes.size(), width, height, luid.LowPart, luid.HighPart);
                if (!handle_) return S_FALSE;
                commands_.assign(first, end);
                width_ = width;
                height_ = height;
                opaque_paper_ = opaque_paper;
            }
            HANDLE shared = nullptr;
            ComPtr<ID2D1Bitmap1> target;
            const auto result = surface.create_shared_worker_bitmap(width, height, &shared, &target);
            if (FAILED(result)) {
                if (GetEnvironmentVariableW(L"LEAFLET_DX12_TRACE", nullptr, 0)) {
                    std::fprintf(stderr, "DX12 shared bitmap: 0x%08lx\n", static_cast<unsigned long>(result));
                }
                unavailable_ = true;
                return S_FALSE;
            }
            const auto rendered = api.render(handle_, scale, left, top, opaque_paper ? 0xffffffff : 0, shared);
            CloseHandle(shared);
            if (rendered != 0) {
                unavailable_ = true;
                return S_FALSE;
            }
            target.CopyTo(bitmap);
            return S_OK;
        } catch (const std::bad_alloc&) {
            reset();
            return S_FALSE;
        }
    }

private:
    void reset() noexcept {
        if (handle_) dx12_tile_api().close(std::exchange(handle_, nullptr));
    }

    static std::vector<std::uint8_t> encode(const Scene& scene, const TilePlan& plan,
                                            std::size_t first, std::size_t end) {
        std::vector<std::uint8_t> bytes;
        const auto append = [&](const auto& value) {
            const auto* first = reinterpret_cast<const std::uint8_t*>(&value);
            bytes.insert(bytes.end(), first, first + sizeof(value));
        };
        append(static_cast<std::uint32_t>(end - first));
        constexpr SpdfD2DTransform identity{1, 0, 0, 1, 0, 0};
        std::vector<bool> mask_scopes;
        for (auto it = plan.commands.begin() + first; it != plan.commands.begin() + end; ++it) {
            const auto index = *it;
            const auto& item = scene.data->commands[index];
            const auto& c = item.command;
            std::uint32_t kind = 0, value = c.uint_values[0];
            std::vector<SpdfD2DPathCommand> rect;
            const auto* path = item.tile_path.get();
            auto even_odd = static_cast<std::uint32_t>(item.even_odd);
            switch (c.type) {
            case SPDF_D2D_SCENE_COMPOSITE_MASK_BEGIN:
                mask_scopes.push_back(true);
                even_odd = c.uint_values[0];
                value = c.uint_values[1];
                [[fallthrough]];
            case SPDF_D2D_SCENE_FILL_RECT:
            case SPDF_D2D_SCENE_RECT_CLIP_PUSH:
                kind = c.type == SPDF_D2D_SCENE_COMPOSITE_MASK_BEGIN ? 8 :
                    (c.type == SPDF_D2D_SCENE_FILL_RECT ? 0 : 1);
                rect = {
                    {SPDF_D2D_PATH_MOVE, {c.values[0], c.values[1]}},
                    {SPDF_D2D_PATH_LINE, {c.values[2], c.values[1]}},
                    {SPDF_D2D_PATH_LINE, {c.values[2], c.values[3]}},
                    {SPDF_D2D_PATH_LINE, {c.values[0], c.values[3]}},
                    {SPDF_D2D_PATH_CLOSE, {}},
                };
                path = &rect;
                break;
            case SPDF_D2D_SCENE_LINEAR_GRADIENT:
            case SPDF_D2D_SCENE_RADIAL_GRADIENT:
                kind = c.type == SPDF_D2D_SCENE_LINEAR_GRADIENT ? 6 : 7;
                value = static_cast<std::uint32_t>(item.stops.size());
                break;
            case SPDF_D2D_SCENE_CLIP_GROUP_PUSH:
                mask_scopes.push_back(false);
                kind = 1;
                break;
            case SPDF_D2D_SCENE_RECT_CLIP_POP: kind = 2; break;
            case SPDF_D2D_SCENE_CLIP_GROUP_POP:
                if (mask_scopes.empty()) return {};
                kind = mask_scopes.back() ? 10 : 2;
                mask_scopes.pop_back();
                break;
            case SPDF_D2D_SCENE_COMPOSITE_MASK_END:
                kind = 9;
                value = static_cast<std::uint32_t>(item.transfer.size());
                break;
            case SPDF_D2D_SCENE_COMPOSITE_PUSH:
                kind = c.uint_values[1] & 2 ? 4 : 3;
                even_odd = c.uint_values[0];
                std::memcpy(&value, &c.values[0], sizeof(value));
                break;
            case SPDF_D2D_SCENE_COMPOSITE_POP: kind = 5; break;
            }
            append(kind);
            append(value);
            append(even_odd);
            append(c.flags & SPDF_D2D_SCENE_HAS_TRANSFORM ? c.transform : identity);
            const auto offset = bytes.size();
            append(std::uint32_t{0});
            const bool gradient = kind == 6 || kind == 7;
            const auto shape_size = bytes.size();
            if (gradient) append(std::uint32_t{0});
            if (path) {
                for (const auto& segment : *path) {
                    append(static_cast<std::uint8_t>(segment.type));
                    const auto points = segment.type == SPDF_D2D_PATH_CUBIC ? 6 :
                        segment.type == SPDF_D2D_PATH_CLOSE ? 0 : 2;
                    for (int i = 0; i < points; ++i) append(static_cast<double>(segment.points[i]));
                }
            }
            if (gradient) {
                const auto shape_length = static_cast<std::uint32_t>(bytes.size() - shape_size - sizeof(std::uint32_t));
                std::memcpy(bytes.data() + shape_size, &shape_length, sizeof(shape_length));
                for (unsigned n = 0; n < 6; ++n) append(c.values[n]);
                for (const auto& stop : item.stops) {
                    append(stop.position);
                    append(stop.argb);
                }
            }
            if (kind == 9)
                for (const auto alpha : item.transfer) append(alpha);
            if (bytes.size() > 16 * 1024 * 1024) return {};
            const auto length = static_cast<std::uint32_t>(bytes.size() - offset - sizeof(std::uint32_t));
            std::memcpy(bytes.data() + offset, &length, sizeof(length));
        }
        return bytes;
    }

    void* handle_ = nullptr;
    UINT32 width_ = 0, height_ = 0;
    std::vector<std::uint32_t> commands_;
    bool opaque_paper_ = false;
    bool unavailable_ = false;
};

struct RasterScratchKey {
    std::array<std::uint8_t, 160> bytes{};
    std::size_t size = 0;

    RasterScratchKey(const Scene::ScratchCache& cache, LUID adapter, LARGE_INTEGER driver,
                     const SpdfD2DTransform& local, float dpi, UINT32 width, UINT32 height) noexcept {
        const auto append = [&](const auto& value) {
            std::memcpy(bytes.data() + size, &value, sizeof(value));
            size += sizeof(value);
        };
        append("Leaflet D2D tile v1");
        append(cache.key);
        append(adapter.LowPart);
        append(adapter.HighPart);
        append(driver.QuadPart);
        append(local);
        append(dpi);
        append(width);
        append(height);
    }
};

bool load_scratch_raster(Surface& surface, const Scene::ScratchCache& cache, const RasterScratchKey& key,
                         LUID adapter, UINT32 width, UINT32 height, ID2D1Bitmap1** bitmap) noexcept {
    const auto& api = dx12_tile_api();
    if (!api.raster_cached || !api.load_raster || !api.raster_cached(cache.root.c_str(), cache.root.size(),
            cache.budget, key.bytes.data(), key.size, adapter.LowPart, adapter.HighPart)) return false;
    HANDLE shared = nullptr;
    ComPtr<ID2D1Bitmap1> target;
    if (FAILED(surface.create_shared_worker_bitmap(width, height, &shared, &target))) return false;
    const auto loaded = api.load_raster(cache.root.c_str(), cache.root.size(), cache.budget,
        key.bytes.data(), key.size, adapter.LowPart, adapter.HighPart, width, height, shared);
    CloseHandle(shared);
    if (!loaded) return false;
    target.CopyTo(bitmap);
    return true;
}

void store_scratch_raster(Surface& surface, const Scene::ScratchCache& cache, const RasterScratchKey& key,
                          ID2D1Bitmap1* bitmap) noexcept {
    const auto& api = dx12_tile_api();
    ComPtr<ID2D1Bitmap1> readable;
    D2D1_MAPPED_RECT mapped{};
    if (!api.store_raster || FAILED(surface.map_worker_bitmap(bitmap, &readable, &mapped))) return;
    const auto dimensions = bitmap->GetPixelSize();
    api.store_raster(cache.root.c_str(), cache.root.size(), cache.budget, key.bytes.data(), key.size,
        dimensions.width, dimensions.height, mapped.bits, mapped.pitch);
    readable->Unmap();
}
