// Included after the retained scene and tile-plan definitions.
struct Dx12TileApi {
    using Open = void* (*)(const std::uint8_t*, std::size_t, UINT32, UINT32, DWORD, LONG);
    using OpenCached = void* (*)(const std::uint8_t*, std::size_t, UINT32, UINT32, DWORD, LONG,
                                 const wchar_t*, std::size_t, std::uint64_t);
    using PageOpen = void* (*)(const std::uint8_t*, std::size_t, DWORD, LONG,
                                 const wchar_t*, std::size_t, std::uint64_t);
    using PageRenderDirect = std::int32_t (*)(void*, std::uint32_t, std::uint32_t, std::uint32_t,
                                            UINT32, UINT32, float, float, float, std::uint32_t,
                                            void*, void*, std::uint64_t, std::uint64_t*);
    using PageRenderAffine = std::int32_t (*)(void*, std::uint32_t, std::uint32_t, std::uint32_t,
                                            UINT32, UINT32, float, float, float, float, float, float,
                                            std::uint32_t, void*, void*, std::uint64_t, std::uint64_t*);
    struct BatchTileDesc {
        std::uint32_t cmd_start;
        std::uint32_t cmd_end;
        std::uint32_t sample_compositing;
        std::uint32_t width;
        std::uint32_t height;
        float m11;
        float m12;
        float m21;
        float m22;
        float dx;
        float dy;
        std::uint32_t background;
        void* texture;
        std::uint64_t wait_graphics_value;
    };
    static_assert(sizeof(BatchTileDesc) == 64, "BatchTileDesc ABI mismatch");
    using PageRenderBatchAffine = std::int32_t (*)(void*, const BatchTileDesc*, std::size_t, void*, std::uint64_t*);
    using PageClose = void (*)(void*);
    using Render = std::int32_t (*)(void*, float, float, float, std::uint32_t, HANDLE);
    using RenderDirect = std::int32_t (*)(void*, float, float, float, std::uint32_t,
                                          void*, void*, std::uint64_t, std::uint64_t*);
    using Close = void (*)(void*);
    using Probe = int (*)(DWORD, LONG);
    using AttachShared = int (*)(const leaflet_d3d12::SharedD3D12Handles*);
    using VramBytes = std::uint64_t (*)();
    using RasterCached = int (*)(const wchar_t*, std::size_t, std::uint64_t,
                                 const std::uint8_t*, std::size_t, DWORD, LONG);
    using LoadRaster = int (*)(const wchar_t*, std::size_t, std::uint64_t,
                              const std::uint8_t*, std::size_t, DWORD, LONG, UINT32, UINT32, HANDLE);
    using LoadRasterDirect = int (*)(const wchar_t*, std::size_t, std::uint64_t,
                                    const std::uint8_t*, std::size_t, DWORD, LONG,
                                    UINT32, UINT32, void*, void*, std::uint64_t, std::uint64_t*);
    using StoreRaster = void (*)(const wchar_t*, std::size_t, std::uint64_t,
                                const std::uint8_t*, std::size_t, UINT32, UINT32, const BYTE*, UINT32);
    HMODULE library = nullptr;
    Open open = nullptr;
    OpenCached open_cached = nullptr;
    PageOpen page_open = nullptr;
    PageRenderDirect page_render_direct = nullptr;
    PageRenderAffine page_render_affine = nullptr;
    PageRenderBatchAffine page_render_batch_affine = nullptr;
    PageClose page_close = nullptr;
    Render render = nullptr;
    RenderDirect render_direct = nullptr;
    Close close = nullptr;
    Probe probe = nullptr;
    Probe prepare_device = nullptr;
    AttachShared attach_shared = nullptr;
    VramBytes vram_bytes = nullptr;
    RasterCached raster_cached = nullptr;
    LoadRaster load_raster = nullptr;
    LoadRasterDirect load_raster_direct = nullptr;
    StoreRaster store_raster = nullptr;

    Dx12TileApi() noexcept = default;
    struct Load {};
    explicit Dx12TileApi(Load) noexcept {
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
        bind(page_open, "leaflet_dx12_page_open");
        bind(page_render_direct, "leaflet_dx12_page_render_direct");
        bind(page_render_affine, "leaflet_dx12_page_render_affine");
        bind(page_render_batch_affine, "leaflet_dx12_page_render_batch_affine");
        bind(page_close, "leaflet_dx12_page_close");
        bind(render, "leaflet_dx12_tile_render_shared");
        bind(render_direct, "leaflet_dx12_tile_render_direct");
        bind(close, "leaflet_dx12_close");
        bind(probe, "leaflet_dx12_probe_storage_adapter");
        bind(prepare_device, "leaflet_dx12_prepare_tile_device");
        bind(attach_shared, "leaflet_dx12_attach_shared_device");
        bind(vram_bytes, "leaflet_dx12_vram_bytes");
        bind(raster_cached, "leaflet_dx12_raster_cached");
        bind(load_raster, "leaflet_dx12_load_raster");
        bind(load_raster_direct, "leaflet_dx12_load_raster_direct");
        bind(store_raster, "leaflet_dx12_store_raster");
    }
    ~Dx12TileApi() { if (library) FreeLibrary(library); }
    bool available() const noexcept { return open && render && close; }
};

const Dx12TileApi& dx12_tile_api() noexcept {
    static const Dx12TileApi unavailable;
    if (tile_backend_policy() == TileBackendPolicy::d2d) {
        ++blocked_dx12_accesses;
        return unavailable;
    }
    // Sharp queues are detached and may still be unwinding at process exit.
    static const auto* api = new (std::nothrow) Dx12TileApi(Dx12TileApi::Load{});
    return api ? *api : unavailable;
}

bool dx12_backend_available() noexcept {
    return tile_backend_policy() != TileBackendPolicy::d2d && dx12_tile_api().available();
}

bool attach_dx12_shared_device(const leaflet_d3d12::SharedD3D12Handles& handles) noexcept {
    const auto attach = dx12_tile_api().attach_shared;
    return attach && attach(&handles) != 0;
}

void sync_dx12_vram_bytes(leaflet_d3d12::SharedD3D12Context& ctx) noexcept {
    if (const auto fn = dx12_tile_api().vram_bytes) {
        ctx.dx12_bytes.store(fn(), std::memory_order_relaxed);
    }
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
constexpr std::size_t MAX_DX12_PAGE_COMMANDS = 262144;
constexpr std::size_t MAX_DX12_PASSES_PER_TILE = 8;
constexpr std::size_t MAX_DX12_PATH_SEGMENTS = 524288;
constexpr std::size_t MAX_DX12_PAGE_BYTES = 96u * 1024u * 1024u;
constexpr std::size_t MAX_DX12_PAGE_IMAGE_BYTES = 64u * 1024u * 1024u;

struct Dx12Pass {
    std::size_t first = 0, end = 0;
    bool empty() const noexcept { return first == end; }
};

struct TileDx12Pass {
    std::size_t plan_first = 0, plan_end = 0;
    std::uint32_t dx12_begin = 0, dx12_end = 0;
    std::uint32_t sample_mode = 0;
    std::uint32_t clear_background = 0;
    std::size_t fills = 0, scopes = 0;
    bool is_pure_dx12 = false;
};

bool dx12_experimental_paint() noexcept {
    static const bool enabled = [] {
        wchar_t value[2]{};
        return GetEnvironmentVariableW(L"LEAFLET_DX12_EXPERIMENTAL_PAINT", value, 2) == 1 &&
            value[0] == L'1';
    }();
    return enabled;
}

bool dx12_supports(const SceneCommand& item, bool experimental, bool lum_mask) noexcept {
    (void)experimental;
    const auto& c = item.command;
    switch (c.type) {
    case SPDF_D2D_SCENE_PATH_FILL:
    case SPDF_D2D_SCENE_PATH_STROKE:
    case SPDF_D2D_SCENE_CLIP_GROUP_PUSH:
    case SPDF_D2D_SCENE_CLIP_PUSH:
        return item.tile_path && !item.tile_path->empty() &&
            item.tile_path->size() <= MAX_DX12_PATH_SEGMENTS;
    case SPDF_D2D_SCENE_COMPOSITE_PUSH:
        if (c.uint_values[1] & 2U) {
            return c.uint_values[1] == 2U && c.uint_values[0] <= 15;
        }
        return (c.uint_values[1] & ~1U) == 0 && c.uint_values[0] <= 15;
    case SPDF_D2D_SCENE_COVERAGE_BEGIN:
    case SPDF_D2D_SCENE_COVERAGE_END:
        return true;
    case SPDF_D2D_SCENE_LINEAR_GRADIENT:
    case SPDF_D2D_SCENE_RADIAL_GRADIENT:
        return item.tile_path && !item.tile_path->empty() &&
            item.tile_path->size() <= MAX_DX12_PATH_SEGMENTS && !item.stops.empty();
    case SPDF_D2D_SCENE_BITMAP:
        return item.cpu_bitmap != nullptr && item.cpu_bitmap->width > 0 &&
            item.cpu_bitmap->height > 0 && c.values[2] > c.values[0] && c.values[3] > c.values[1];
    case SPDF_D2D_SCENE_BACKDROP_BITMAP:
        return item.cpu_bitmap != nullptr && item.cpu_bitmap->width > 0 &&
            item.cpu_bitmap->height > 0 && c.values[2] > c.values[0] && c.values[3] > c.values[1];
    case SPDF_D2D_SCENE_MESH:
        return !item.mesh_vertices.empty() && (item.mesh_vertices.size() % 18) == 0 &&
            (item.mesh_vertices.size() / 18) <= 65536;
    case SPDF_D2D_SCENE_PATTERN:
        return item.pattern != nullptr && item.pattern->cpu_bitmap != nullptr &&
            item.pattern->cpu_bitmap->width > 0 && item.pattern->cpu_bitmap->height > 0 &&
            c.values[2] > c.values[0] && c.values[3] > c.values[1] &&
            item.pattern->cell.right > item.pattern->cell.left &&
            item.pattern->cell.bottom > item.pattern->cell.top;
    case SPDF_D2D_SCENE_COMPOSITE_MASK_BEGIN:
    case SPDF_D2D_SCENE_MASK_BEGIN:
        return c.uint_values[0] == 0 || lum_mask;
    case SPDF_D2D_SCENE_COMPOSITE_MASK_END:
    case SPDF_D2D_SCENE_MASK_END:
    case SPDF_D2D_SCENE_OPACITY_PUSH:
    case SPDF_D2D_SCENE_LAYER_POP:
    case SPDF_D2D_SCENE_FILL_RECT:
    case SPDF_D2D_SCENE_COMPOSITE_POP:
    case SPDF_D2D_SCENE_CLIP_GROUP_POP:
    case SPDF_D2D_SCENE_CLIP_POP:
    case SPDF_D2D_SCENE_RECT_CLIP_PUSH:
    case SPDF_D2D_SCENE_RECT_CLIP_POP:
        return true;
    default:
        return false;
    }
}

namespace dx12_detail {

inline bool is_dx12_fill(const SpdfD2DSceneCommand& c, bool advanced) noexcept {
    (void)advanced;
    if (c.type == SPDF_D2D_SCENE_PATH_FILL || c.type == SPDF_D2D_SCENE_PATH_STROKE ||
            c.type == SPDF_D2D_SCENE_FILL_RECT) {
        return (c.uint_values[0] >> 24) != 0;
    }
    if (c.type == SPDF_D2D_SCENE_BITMAP) {
        return c.values[4] > 0.0f;
    }
    return c.type == SPDF_D2D_SCENE_LINEAR_GRADIENT || c.type == SPDF_D2D_SCENE_RADIAL_GRADIENT ||
        c.type == SPDF_D2D_SCENE_BACKDROP_BITMAP || c.type == SPDF_D2D_SCENE_MESH ||
        c.type == SPDF_D2D_SCENE_PATTERN;
}

inline bool is_opaque_white_paper(const SpdfD2DSceneCommand& c) noexcept {
    return c.type == SPDF_D2D_SCENE_FILL_RECT && c.flags == 0 && c.uint_values[0] == 0xffffffff;
}

inline bool append_dx12_commands(const Scene& scene, const std::uint32_t* indices, std::size_t count,
                                 std::vector<std::uint8_t>& bytes) {
    constexpr SpdfD2DTransform identity{1, 0, 0, 1, 0, 0};
    const auto append = [&](const auto& value) {
        const auto* first = reinterpret_cast<const std::uint8_t*>(&value);
        bytes.insert(bytes.end(), first, first + sizeof(value));
    };
    if(!scene.data->ink_page.empty()){
        if(bytes.size()!=4)return false;
        bytes[3]|=0x80;
        append(static_cast<uint32_t>(scene.data->ink_page.size()/4));
        bytes.insert(bytes.end(),scene.data->ink_page.begin(),scene.data->ink_page.end());
    }
    std::vector<bool> clip_group_is_mask;
    std::vector<bool> clip_is_mask;
    std::unordered_map<const Surface::CpuBitmap*, std::uint32_t> bitmap_ids;
    std::unordered_map<const void*, std::uint32_t> lut_ids;
    std::size_t total_image_bytes = 0;
    const auto lut_gray = scene.owner ? scene.owner->luminosity_lut_gray() : nullptr;
    const auto lut_edge = scene.owner ? scene.owner->luminosity_lut_edge() : 0u;
    bool lut_emitted = false;
    for (std::size_t n = 0; n < count; ++n) {
        const auto index = indices[n];
        const auto& item = scene.data->commands[index];
        const auto& c = item.command;
        std::uint32_t kind = 0, value = c.uint_values[0];
        std::vector<SpdfD2DPathCommand> rect;
        const auto* path = item.tile_path.get();
        auto even_odd = static_cast<std::uint32_t>(item.even_odd ? 1u : 0u);
        switch (c.type) {
        case SPDF_D2D_SCENE_COMPOSITE_MASK_BEGIN:
            clip_group_is_mask.push_back(true);
            even_odd = c.uint_values[0] ? 1u : 0u;
            if (even_odd && lut_gray && lut_edge >= 2) even_odd |= 4u;
            value = c.uint_values[1];
            kind = 8;
            rect = {
                {SPDF_D2D_PATH_MOVE, {c.values[0], c.values[1]}},
                {SPDF_D2D_PATH_LINE, {c.values[2], c.values[1]}},
                {SPDF_D2D_PATH_LINE, {c.values[2], c.values[3]}},
                {SPDF_D2D_PATH_LINE, {c.values[0], c.values[3]}},
                {SPDF_D2D_PATH_CLOSE, {}},
            };
            path = &rect;
            break;
        case SPDF_D2D_SCENE_MASK_BEGIN:
            clip_is_mask.push_back(true);
            even_odd = c.uint_values[0] ? 1u : 0u;
            if (even_odd && lut_gray && lut_edge >= 2) even_odd |= 4u;
            value = c.uint_values[1];
            kind = 8;
            rect = {
                {SPDF_D2D_PATH_MOVE, {c.values[0], c.values[1]}},
                {SPDF_D2D_PATH_LINE, {c.values[2], c.values[1]}},
                {SPDF_D2D_PATH_LINE, {c.values[2], c.values[3]}},
                {SPDF_D2D_PATH_LINE, {c.values[0], c.values[3]}},
                {SPDF_D2D_PATH_CLOSE, {}},
            };
            path = &rect;
            break;
        case SPDF_D2D_SCENE_FILL_RECT:
        case SPDF_D2D_SCENE_RECT_CLIP_PUSH:
            kind = (c.type == SPDF_D2D_SCENE_FILL_RECT) ? 0 : 1;
            rect = {
                {SPDF_D2D_PATH_MOVE, {c.values[0], c.values[1]}},
                {SPDF_D2D_PATH_LINE, {c.values[2], c.values[1]}},
                {SPDF_D2D_PATH_LINE, {c.values[2], c.values[3]}},
                {SPDF_D2D_PATH_LINE, {c.values[0], c.values[3]}},
                {SPDF_D2D_PATH_CLOSE, {}},
            };
            path = &rect;
            break;
        case SPDF_D2D_SCENE_PATH_STROKE:
            kind = item.hairline ? 12u : 0u;
            value = c.uint_values[0];
            even_odd = (item.hairline && item.dashes && !item.dashes->empty()) ? 1u : 0u;
            break;
        case SPDF_D2D_SCENE_BITMAP: {
            if (!item.cpu_bitmap) return false;
            kind = 11;
            const float op = std::clamp(c.values[4], 0.0f, 1.0f);
            std::memcpy(&value, &op, sizeof(value));
            even_odd = c.uint_values[0] ? 1u : 0u;
            path = nullptr;
            break;
        }
        case SPDF_D2D_SCENE_BACKDROP_BITMAP: {
            if (!item.cpu_bitmap) return false;
            kind = 11;
            const float op = 1.0f;
            std::memcpy(&value, &op, sizeof(value));
            even_odd = (c.uint_values[0] ? 1u : 0u) | 2u;
            path = nullptr;
            break;
        }
        case SPDF_D2D_SCENE_PATTERN: {
            if (!item.pattern || !item.pattern->cpu_bitmap) return false;
            kind = 11;
            const float op = 1.0f;
            std::memcpy(&value, &op, sizeof(value));
            even_odd = 1u | 4u;
            path = nullptr;
            break;
        }
        case SPDF_D2D_SCENE_MESH:
            kind = 13;
            value = static_cast<std::uint32_t>(item.mesh_vertices.size() / 18);
            even_odd = 0;
            path = nullptr;
            break;
        case SPDF_D2D_SCENE_LINEAR_GRADIENT:
        case SPDF_D2D_SCENE_RADIAL_GRADIENT:
            kind = c.type == SPDF_D2D_SCENE_LINEAR_GRADIENT ? 6 : 7;
            value = static_cast<std::uint32_t>(item.stops.size());
            break;
        case SPDF_D2D_SCENE_CLIP_GROUP_PUSH:
            clip_group_is_mask.push_back(false);
            kind = 1;
            even_odd |= 2u;
            break;
        case SPDF_D2D_SCENE_CLIP_PUSH:
            clip_is_mask.push_back(false);
            kind = 1;
            break;
        case SPDF_D2D_SCENE_RECT_CLIP_POP:
            kind = 2;
            break;
        case SPDF_D2D_SCENE_CLIP_POP:
            if (clip_is_mask.empty()) return false;
            kind = clip_is_mask.back() ? 10 : 2;
            clip_is_mask.pop_back();
            break;
        case SPDF_D2D_SCENE_CLIP_GROUP_POP:
            if (clip_group_is_mask.empty()) return false;
            kind = clip_group_is_mask.back() ? 10 : 2;
            clip_group_is_mask.pop_back();
            break;
        case SPDF_D2D_SCENE_MASK_END:
        case SPDF_D2D_SCENE_COMPOSITE_MASK_END:
            kind = 9;
            value = static_cast<std::uint32_t>(item.transfer.size());
            break;
        case SPDF_D2D_SCENE_OPACITY_PUSH:
            kind = 3;
            even_odd = 0;
            std::memcpy(&value, &c.values[0], sizeof(value));
            break;
        case SPDF_D2D_SCENE_COMPOSITE_PUSH:
            kind = (c.uint_values[1] & 2) ? 4 : 3;
            even_odd = (c.uint_values[1] & 2)
                ? (c.uint_values[0] ? (c.uint_values[0] | 0x200u) : 0u)
                : (c.uint_values[0] | ((c.uint_values[1] & 1) ? 0x100u : 0u));
            std::memcpy(&value, &c.values[0], sizeof(value));
            break;
        case SPDF_D2D_SCENE_COVERAGE_BEGIN:
            kind = 14;
            value = 0;
            even_odd = 0;
            path = nullptr;
            break;
        case SPDF_D2D_SCENE_COVERAGE_END:
            kind = 15;
            value = 0;
            even_odd = 0;
            path = nullptr;
            break;
        case SPDF_D2D_SCENE_LAYER_POP:
        case SPDF_D2D_SCENE_COMPOSITE_POP:
            kind = 5;
            break;
        }
        // Bit 14 carries a local-space stroke, including stroked clip outlines.
        if (item.stroke.width > 0) {
            if (kind == 0) kind = 12;
            if (kind != 1 && kind != 12) return false;
            even_odd = 0x4000u;
        }
        append(kind);
        append(value);
        append(even_odd);
        append(c.flags & SPDF_D2D_SCENE_HAS_TRANSFORM ? c.transform : identity);
        const auto offset = bytes.size();
        append(std::uint32_t{0});
        const bool has_len_prefix = item.stroke.width > 0 || (kind == 6 || kind == 7) ||
            (kind == 8 && (even_odd & 4u) != 0) ||
            (kind == 12 && (even_odd & 1u) != 0);
        const auto shape_size = bytes.size();
        if (has_len_prefix) append(std::uint32_t{0});
        if (path) {
            for (const auto& segment : *path) {
                append(static_cast<std::uint8_t>(segment.type));
                const auto points = segment.type == SPDF_D2D_PATH_CUBIC ? 6 :
                    segment.type == SPDF_D2D_PATH_CLOSE ? 0 : 2;
                for (int i = 0; i < points; ++i) append(static_cast<double>(segment.points[i]));
            }
        }
        if (has_len_prefix) {
            const auto shape_length = static_cast<std::uint32_t>(bytes.size() - shape_size - sizeof(std::uint32_t));
            std::memcpy(bytes.data() + shape_size, &shape_length, sizeof(shape_length));
        }
        if (item.stroke.width > 0) {
            const auto& st = item.stroke;
            append(st.width);
            append(st.miter);
            append(st.caps_join);
            append(st.phase);
            append(static_cast<std::uint32_t>(st.pattern ? st.pattern->size() : 0));
            if (st.pattern) for (float v : *st.pattern) append(v);
        } else if (kind == 6 || kind == 7) {
            for (unsigned v = 0; v < 6; ++v) append(c.values[v]);
            for (const auto& stop : item.stops) {
                append(stop.position);
                append(stop.argb);
            }
        } else if (kind == 8 && (even_odd & 4u) != 0 && lut_gray && lut_edge >= 2) {
            const std::uint32_t lut_flags = lut_emitted ? 0u : 1u;
            append(lut_flags);
            append(lut_edge);
            if (!lut_emitted) {
                if (bytes.size() + lut_gray->size() > MAX_DX12_PAGE_BYTES) return false;
                bytes.insert(bytes.end(), lut_gray->begin(), lut_gray->end());
                lut_emitted = true;
            }
        } else if (kind == 12 && (even_odd & 1u) != 0 && item.dashes && !item.dashes->empty()) {
            append(item.dash_offset);
            append(c.values[0]);
            append(static_cast<std::uint32_t>(item.dashes->size()));
            for (const float d : *item.dashes) append(d);
        }
        if (kind == 11) {
            const auto* bm = (c.type == SPDF_D2D_SCENE_PATTERN && item.pattern)
                ? item.pattern->cpu_bitmap.get() : item.cpu_bitmap.get();
            if (!bm) return false;
            auto found = bitmap_ids.find(bm);
            std::uint32_t flags = 0;
            std::uint32_t img_id = 0;
            if (found == bitmap_ids.end()) {
                if (total_image_bytes + bm->bgra.size() > MAX_DX12_PAGE_IMAGE_BYTES) return false;
                total_image_bytes += bm->bgra.size();
                img_id = static_cast<std::uint32_t>(bitmap_ids.size());
                bitmap_ids.emplace(bm, img_id);
                flags = 1;
            } else {
                img_id = found->second;
            }
            // 2 defines a color table, 3 references a prior table in this packet.
            if(flags && bm->cmyk_lut) flags=lut_ids.count(bm->cmyk_lut.get()) ? 3u : 2u;
            append(flags);
            append(img_id);
            append(static_cast<std::uint32_t>(bm->width));
            append(static_cast<std::uint32_t>(bm->height));
            append(c.values[0]);
            append(c.values[1]);
            append(c.values[2]);
            append(c.values[3]);
            if (even_odd & 4u) {
                append(item.pattern->cell.left);
                append(item.pattern->cell.top);
                append(item.pattern->cell.right);
                append(item.pattern->cell.bottom);
            }
            if(flags>=2){
                const auto& lut=*bm->cmyk_lut;
                if(flags==2){
                    if(total_image_bytes+lut.size()>MAX_DX12_PAGE_IMAGE_BYTES ||
                       bytes.size()+4+lut.size()>MAX_DX12_PAGE_BYTES)return false;
                    lut_ids.emplace(&lut,img_id);
                    total_image_bytes+=lut.size();
                    bytes.insert(bytes.end(),lut.begin(),lut.end());
                }else append(lut_ids.at(&lut));
            }
            if (flags != 0) {
                if (bytes.size() + bm->bgra.size() > MAX_DX12_PAGE_BYTES) return false;
                bytes.insert(bytes.end(), bm->bgra.begin(), bm->bgra.end());
            }
        }
        if (kind == 13 && !item.mesh_vertices.empty()) {
            const auto mesh_bytes = item.mesh_vertices.size() * sizeof(float);
            if (bytes.size() + mesh_bytes > MAX_DX12_PAGE_BYTES) return false;
            const auto* raw = reinterpret_cast<const std::uint8_t*>(item.mesh_vertices.data());
            bytes.insert(bytes.end(), raw, raw + mesh_bytes);
        }
        if (kind == 9)
            for (const auto alpha : item.transfer) append(alpha);
        if (bytes.size() > MAX_DX12_PAGE_BYTES) return false;
        const auto length = static_cast<std::uint32_t>(bytes.size() - offset - sizeof(std::uint32_t));
        std::memcpy(bytes.data() + offset, &length, sizeof(length));
    }
    return clip_group_is_mask.empty() && clip_is_mask.empty();
}

}  // namespace dx12_detail

inline Dx12PagePlan plan_dx12_page(const Scene& scene, TileBackendPolicy policy, bool force_all = false) noexcept {
    Dx12PagePlan result;
    if ((policy == TileBackendPolicy::d2d && !force_all) || !scene.data) {
        return result;
    }
    const auto& commands = scene.data->commands;
    const auto count = commands.size();
    if (count == 0 || count > MAX_DX12_PAGE_COMMANDS) return result;
    const bool advanced = policy == TileBackendPolicy::prefer_dx12 && dx12_experimental_paint();
    const bool lum_mask = (scene.owner && scene.owner->luminosity_lut_edge() >= 2) ||
        (policy == TileBackendPolicy::prefer_dx12 && dx12_experimental_paint());
    const auto* roles = scene.replay ? &scene.replay->replay_roles : nullptr;

    try {
        std::vector<std::size_t> match_end(count, SIZE_MAX);
        {
            struct OpenFrame { std::size_t index; std::uint32_t close_type; };
            std::vector<OpenFrame> stack;
            for (std::size_t i = 0; i < count; ++i) {
                const auto type = commands[i].command.type;
                if (const auto close = tile_scope_close(type)) {
                    stack.push_back({i, close});
                } else if (tile_scope_end(type)) {
                    if (stack.empty() || stack.back().close_type != type) return result;
                    match_end[stack.back().index] = i;
                    stack.pop_back();
                } else {
                    match_end[i] = i;
                }
            }
            if (!stack.empty()) return result;
        }

        struct UnitStats {
            bool supported = false;
            std::size_t fills = 0, paths = 0, scopes = 0, segments = 0, image_bytes = 0;
            std::uint32_t sample_mode = 0;
        };
        std::unordered_map<const Surface::CpuBitmap*, std::uint32_t> seen_bitmaps;
        std::size_t seen_image_bytes = 0;
        const bool trace_enabled = GetEnvironmentVariableW(L"LEAFLET_DX12_TRACE", nullptr, 0) != 0;
        const auto analyze_range = [&](std::size_t first, std::size_t last_incl, bool allow_top_blend, bool trace_fail = false) -> UnitStats {
            UnitStats stats;
            struct Frame { std::uint32_t open_type; std::uint32_t close_type; bool isolated; };
            std::vector<Frame> stack;
            std::unordered_map<const Surface::CpuBitmap*, bool> range_bitmaps;
            std::size_t iso_depth = 0;
            std::size_t pending_coverage = 0;
            bool has_advanced = false;
            const auto log_fail = [&](const char* reason, std::size_t k) {
                if (!trace_fail || !trace_enabled) return;
                if (k < commands.size()) {
                    const auto& item = commands[k];
                    const auto& c = item.command;
                    const std::ptrdiff_t path_segs = item.tile_path ? static_cast<std::ptrdiff_t>(item.tile_path->size()) : -1;
                    std::fprintf(stderr,
                        "DX12 full-page blocked (%s) at k=%zu/%zu type=%u path=%td cpu_bm=%d u=[%u,%u] v=[%.3f,%.3f,%.3f,%.3f] stack=%zu img_bytes=%zu\n",
                        reason, k, count, c.type, path_segs, item.cpu_bitmap ? 1 : 0,
                        c.uint_values[0], c.uint_values[1],
                        c.values[0], c.values[1], c.values[2], c.values[3],
                        stack.size(), stats.image_bytes);
                } else {
                    std::fprintf(stderr, "DX12 full-page blocked (%s) stack=%zu\n", reason, stack.size());
                }
            };
            for (std::size_t k = first; k <= last_incl; ++k) {
                const auto& item = commands[k];
                const auto& c = item.command;
                const auto type = c.type;
                if (!dx12_supports(item, advanced, lum_mask)) { log_fail("unsupported_cmd", k); return {}; }
                if (dx12_detail::is_dx12_fill(c, advanced) && k != 0) ++stats.fills;
                if ((type == SPDF_D2D_SCENE_PATH_FILL || type == SPDF_D2D_SCENE_PATH_STROKE) && item.tile_path) {
                    ++stats.paths;
                    stats.segments += item.tile_path->size();
                }
                if ((type == SPDF_D2D_SCENE_BITMAP || type == SPDF_D2D_SCENE_BACKDROP_BITMAP ||
                        type == SPDF_D2D_SCENE_PATTERN)) {
                    const auto* bm = (type == SPDF_D2D_SCENE_PATTERN && item.pattern)
                        ? item.pattern->cpu_bitmap.get() : item.cpu_bitmap.get();
                    if (bm) {
                        has_advanced = true;
                        if (range_bitmaps.emplace(bm, true).second) {
                            stats.image_bytes += bm->bgra.size();
                            if (stats.image_bytes > MAX_DX12_PAGE_IMAGE_BYTES) { log_fail("image_bytes_limit", k); return {}; }
                        }
                    }
                }
                if ((type == SPDF_D2D_SCENE_CLIP_GROUP_PUSH || type == SPDF_D2D_SCENE_COMPOSITE_PUSH ||
                        type == SPDF_D2D_SCENE_OPACITY_PUSH || type == SPDF_D2D_SCENE_MASK_BEGIN ||
                        type == SPDF_D2D_SCENE_COMPOSITE_MASK_BEGIN) &&
                        !(roles && k < roles->size() && ((*roles)[k] & (Scene::SimpleOpen | Scene::Noop)))) {
                    ++stats.scopes;
                }
                if (type == SPDF_D2D_SCENE_LINEAR_GRADIENT || type == SPDF_D2D_SCENE_RADIAL_GRADIENT ||
                        type == SPDF_D2D_SCENE_MASK_BEGIN || type == SPDF_D2D_SCENE_MASK_END ||
                        type == SPDF_D2D_SCENE_COMPOSITE_MASK_BEGIN || type == SPDF_D2D_SCENE_COMPOSITE_MASK_END ||
                        type == SPDF_D2D_SCENE_COVERAGE_BEGIN || type == SPDF_D2D_SCENE_COVERAGE_END ||
                        item.stroke.width > 0 || (type == SPDF_D2D_SCENE_PATH_STROKE && item.hairline) ||
                        type == SPDF_D2D_SCENE_MESH) {
                    has_advanced = true;
                }
                if (const auto close = tile_scope_close(type)) {
                    bool iso = false;
                    if (type == SPDF_D2D_SCENE_OPACITY_PUSH || type == SPDF_D2D_SCENE_COVERAGE_BEGIN) {
                        iso = true;
                        ++iso_depth;
                        if (type == SPDF_D2D_SCENE_OPACITY_PUSH && c.values[0] < 1.0f) has_advanced = true;
                    } else if (type == SPDF_D2D_SCENE_COMPOSITE_PUSH) {
                        const bool is_iso = (c.uint_values[1] & 2U) == 0;
                        const bool is_ko = (c.uint_values[1] & 1U) != 0;
                        if (c.uint_values[0] != 0) {
                            if (!allow_top_blend && iso_depth == 0) { log_fail("top_blend", k); return {}; }
                            if (!is_iso) {
                                if (pending_coverage == 0) { log_fail("missing_coverage", k); return {}; }
                                --pending_coverage;
                            }
                            has_advanced = true;
                        }
                        if (is_ko) has_advanced = true;
                        if (is_iso) {
                            iso = true;
                            ++iso_depth;
                        }
                    }
                    stack.push_back({type, close, iso});
                    if (stack.size() > 32) { log_fail("stack_depth", k); return {}; }
                } else if (tile_scope_end(type)) {
                    if (stack.empty() || stack.back().close_type != type) { log_fail("stack_mismatch", k); return {}; }
                    if (type == SPDF_D2D_SCENE_COVERAGE_END) ++pending_coverage;
                    if (stack.back().isolated) --iso_depth;
                    stack.pop_back();
                }
            }
            if (!stack.empty() || pending_coverage != 0) { log_fail("stack_unclosed", count); return {}; }
            stats.supported = true;
            stats.sample_mode = has_advanced ? 4u : 3u;
            return stats;
        };

        // 1. Fast full-page check (skipping only leading paper FILL_RECT when counting fills).
        const auto full = analyze_range(0, count - 1, true, true);
        if (full.supported && (full.fills > 0 || force_all)) {
            const std::size_t min_full = (force_all || policy != TileBackendPolicy::draw_calls) ? 1 : DX12_MIN_FILLS;
            const bool eligible = (!force_all && policy == TileBackendPolicy::automatic)
                ? (full.fills >= DX12_MIN_FILLS && (full.scopes >= 24 || (full.paths >= DX12_FLAT_PATH_FILLS && full.segments >= 8192)))
                : (force_all || full.fills >= min_full);
            if (eligible) {
                Dx12PageSpan span;
                span.scene_begin = 0;
                span.scene_end = count;
                span.dx12_begin = 0;
                span.dx12_end = static_cast<std::uint32_t>(count);
                span.sample_mode = scene.data->ink_page.empty() ? full.sample_mode : 4u;
                span.fills = full.fills;
                span.paths = full.paths;
                span.scopes = full.scopes;
                span.segments = full.segments;
                span.is_full_page = true;
                result.spans.push_back(span);
                result.valid = true;
                return result;
            }
        }
        if (!roles) return result;

        // 2. Scope-penetrating walk for hybrid pages.
        std::vector<Dx12PageSpan> candidates;
        std::size_t packed_total = 0;
        const std::size_t min_span_fills = policy == TileBackendPolicy::prefer_dx12 ? 1 : 8;
        const std::size_t min_span_scopes = policy == TileBackendPolicy::prefer_dx12 ? 1 : 8;

        auto walk = [&](auto&& self, std::size_t start, std::size_t end, bool in_knockout, bool in_mask) -> void {
            std::size_t run_begin = SIZE_MAX;
            std::size_t run_fills = 0, run_paths = 0, run_scopes = 0, run_segments = 0;
            std::uint32_t run_mode = 0;
            const auto flush_run = [&](std::size_t run_end) {
                if (run_begin == SIZE_MAX || run_end <= run_begin) return;
                const auto span_cmds = run_end - run_begin;
                if ((run_fills >= min_span_fills || run_scopes >= min_span_scopes) &&
                        packed_total + span_cmds <= MAX_DX12_PAGE_COMMANDS) {
                    Dx12PageSpan span;
                    span.scene_begin = run_begin;
                    span.scene_end = run_end;
                    span.sample_mode = run_mode;
                    span.fills = run_fills;
                    span.paths = run_paths;
                    span.scopes = run_scopes;
                    span.segments = run_segments;
                    candidates.push_back(span);
                    packed_total += span_cmds;
                }
                run_begin = SIZE_MAX;
                run_fills = run_paths = run_scopes = run_segments = 0;
                run_mode = 0;
            };

            std::size_t i = start;
            while (i < end) {
                if (i == 0 && commands[0].command.type == SPDF_D2D_SCENE_FILL_RECT) {
                    ++i;
                    continue;
                }
                const auto u_end = match_end[i];
                auto stats = (!in_knockout && !in_mask)
                    ? analyze_range(i, u_end, false) : UnitStats{};
                if (stats.supported && stats.image_bytes > 0) {
                    std::size_t added = 0;
                    for (std::size_t k = i; k <= u_end; ++k) {
                        const auto& it = commands[k];
                        if (it.command.type == SPDF_D2D_SCENE_BITMAP && it.cpu_bitmap) {
                            const auto* bm = it.cpu_bitmap.get();
                            if (seen_bitmaps.find(bm) == seen_bitmaps.end()) {
                                added += bm->bgra.size();
                            }
                        }
                    }
                    if (seen_image_bytes + added > MAX_DX12_PAGE_IMAGE_BYTES) {
                        stats.supported = false;
                    } else if (added > 0) {
                        seen_image_bytes += added;
                        for (std::size_t k = i; k <= u_end; ++k) {
                            const auto& it = commands[k];
                            if (it.command.type == SPDF_D2D_SCENE_BITMAP && it.cpu_bitmap) {
                                seen_bitmaps.emplace(it.cpu_bitmap.get(), 1u);
                            }
                        }
                    }
                }
                if (stats.supported && !in_knockout && !in_mask) {
                    if (run_begin == SIZE_MAX) run_begin = i;
                    run_fills += stats.fills;
                    run_paths += stats.paths;
                    run_scopes += stats.scopes;
                    run_segments += stats.segments;
                    run_mode = (run_mode == 4u || stats.sample_mode == 4u) ? 4u : 3u;
                } else {
                    flush_run(i);
                    if (u_end > i && !in_mask) {
                        const auto& c = commands[i].command;
                        const bool child_in_mask = in_mask ||
                            c.type == SPDF_D2D_SCENE_MASK_BEGIN ||
                            c.type == SPDF_D2D_SCENE_COMPOSITE_MASK_BEGIN;
                        bool child_in_ko = in_knockout;
                        if (c.type == SPDF_D2D_SCENE_COMPOSITE_PUSH) {
                            child_in_ko = (c.uint_values[1] & 1U) != 0;
                        } else if (c.type == SPDF_D2D_SCENE_CLIP_GROUP_PUSH) {
                            child_in_ko = false;
                        }
                        self(self, i + 1, u_end, child_in_ko, child_in_mask);
                    }
                }
                i = u_end + 1;
            }
            flush_run(end);
        };

        walk(walk, 0, count, false, false);
        if (candidates.empty()) return result;

        std::size_t total_fills = 0, total_paths = 0, total_scopes = 0, total_segments = 0;
        for (const auto& s : candidates) {
            total_fills += s.fills;
            total_paths += s.paths;
            total_scopes += s.scopes;
            total_segments += s.segments;
        }
        bool page_eligible = policy == TileBackendPolicy::prefer_dx12 ? total_fills >= 1
            : (total_fills >= DX12_MIN_FILLS || total_scopes >= 24);
        if (policy == TileBackendPolicy::automatic) {
            page_eligible = total_fills >= DX12_MIN_FILLS &&
                (total_scopes >= 24 || (total_paths >= DX12_FLAT_PATH_FILLS && total_segments >= 8192));
        }
        if (!page_eligible) return result;

        std::uint32_t dx_cursor = 0;
        for (auto& s : candidates) {
            const auto len = static_cast<std::uint32_t>(s.scene_end - s.scene_begin);
            s.dx12_begin = dx_cursor;
            dx_cursor += len;
            s.dx12_end = dx_cursor;
        }
        result.spans = std::move(candidates);
        result.valid = true;
    } catch (const std::bad_alloc&) {
        result.spans.clear();
        result.valid = false;
    }
    return result;
}

inline std::vector<std::uint8_t> encode_spans(const Scene& scene, const std::vector<Dx12PageSpan>& spans) {
    std::vector<std::uint8_t> bytes;
    if (spans.empty()) return bytes;
    std::uint32_t total_cmds = 0;
    for (const auto& span : spans) total_cmds += static_cast<std::uint32_t>(span.scene_end - span.scene_begin);
    if (total_cmds == 0 || total_cmds > MAX_DX12_PAGE_COMMANDS) return bytes;
    const auto* first_bytes = reinterpret_cast<const std::uint8_t*>(&total_cmds);
    bytes.insert(bytes.end(), first_bytes, first_bytes + sizeof(total_cmds));
    std::vector<std::uint32_t> indices;
    indices.reserve(total_cmds);
    for (const auto& span : spans) {
        const auto len = span.scene_end - span.scene_begin;
        for (std::size_t k = 0; k < len; ++k) {
            indices.push_back(static_cast<std::uint32_t>(span.scene_begin + k));
        }
    }
    if (!dx12_detail::append_dx12_commands(scene, indices.data(), indices.size(), bytes)) {
        return {};
    }
    return bytes;
}

inline std::vector<TileDx12Pass> select_tile_dx12_passes(
        const Dx12PagePlan& page_plan, const Scene& scene, const TilePlan& plan,
        TileBackendPolicy policy, const SpdfD2DTransform& local, float dpi,
        UINT32 width, UINT32 height) noexcept {
    std::vector<TileDx12Pass> passes;
    if (!page_plan.valid || page_plan.spans.empty() || plan.commands.empty() ||
            !scene.data || !scene.replay) {
        return passes;
    }
    const auto& commands = scene.data->commands;
    const auto& roles = scene.replay->replay_roles;
    const bool advanced = policy == TileBackendPolicy::prefer_dx12 && dx12_experimental_paint();

    // Two-pointer scan mapping each page span [scene_begin, scene_end) to plan.commands.
    std::size_t p = 0;
    const std::size_t plan_count = plan.commands.size();
    for (const auto& span : page_plan.spans) {
        while (p < plan_count && plan.commands[p] < span.scene_begin) ++p;
        const std::size_t p_first = p;
        std::size_t visible_fills = 0, visible_scopes = 0;
        while (p < plan_count && plan.commands[p] < span.scene_end) {
            const auto idx = plan.commands[p];
            const auto& cmd = commands[idx].command;
            const auto type = cmd.type;
            if (dx12_detail::is_dx12_fill(cmd, advanced) && idx != 0) ++visible_fills;
            if ((type == SPDF_D2D_SCENE_CLIP_GROUP_PUSH || type == SPDF_D2D_SCENE_COMPOSITE_PUSH ||
                    type == SPDF_D2D_SCENE_OPACITY_PUSH || type == SPDF_D2D_SCENE_MASK_BEGIN ||
                    type == SPDF_D2D_SCENE_COMPOSITE_MASK_BEGIN) &&
                    !(roles[idx] & (Scene::SimpleOpen | Scene::Noop))) {
                ++visible_scopes;
            }
            ++p;
        }
        if (p == p_first) continue;
        // Skip passes that have zero visible fills AND only empty wrappers unless full page.
        if (visible_fills == 0 && visible_scopes == 0 && !span.is_full_page) continue;

        TileDx12Pass candidate;
        candidate.plan_first = p_first;
        candidate.plan_end = p;
        candidate.dx12_begin = span.dx12_begin;
        candidate.dx12_end = span.dx12_end;
        candidate.sample_mode = span.sample_mode;
        candidate.fills = visible_fills;
        candidate.scopes = visible_scopes;

        if (!passes.empty() && passes.back().plan_end == candidate.plan_first &&
                passes.back().dx12_end == candidate.dx12_begin) {
            passes.back().plan_end = candidate.plan_end;
            passes.back().dx12_end = candidate.dx12_end;
            passes.back().sample_mode = (passes.back().sample_mode == 4u || candidate.sample_mode == 4u) ? 4u : 3u;
            passes.back().fills += candidate.fills;
            passes.back().scopes += candidate.scopes;
        } else {
            passes.push_back(candidate);
        }
    }

    if (passes.empty()) return passes;

    // Check if one pass covers the entire tile (ignoring leading paper / Noop root wrappers).
    const auto scale = local.m11 * dpi / 96.f;
    const auto left = -local.dx / local.m11;
    const auto top = -local.dy / local.m22;
    if (passes.size() == 1) {
        auto& single = passes.front();
        std::size_t eff_first = 0, eff_end = plan_count;
        while (eff_first < eff_end && (roles[plan.commands[eff_first]] & Scene::Noop) &&
                eff_first < single.plan_first) {
            ++eff_first;
        }
        while (eff_end > eff_first && (roles[plan.commands[eff_end - 1]] & Scene::Noop) &&
                eff_end > single.plan_end) {
            --eff_end;
        }
        bool has_opaque_paper = false;
        if (eff_first < eff_end && plan.commands[eff_first] == 0) {
            const auto& paper = commands[0].command;
            has_opaque_paper = dx12_detail::is_opaque_white_paper(paper) &&
                paper.values[0] <= left && paper.values[1] <= top &&
                paper.values[2] >= left + width / scale &&
                paper.values[3] >= top + height / scale;
            if (eff_first < single.plan_first && has_opaque_paper) {
                ++eff_first;
            }
        }
        if (single.plan_first <= eff_first && single.plan_end >= eff_end) {
            single.plan_first = 0;
            single.plan_end = plan_count;
            single.is_pure_dx12 = true;
            if (has_opaque_paper) {
                single.clear_background = 0xffffffffu;
                if (commands[0].command.type == SPDF_D2D_SCENE_FILL_RECT &&
                        page_plan.spans.front().scene_begin == 0 &&
                        single.dx12_begin + 1 < single.dx12_end) {
                    single.dx12_begin += 1;
                }
            }
            return passes;
        }
    }

    // Filter worthwhile partial passes.
    const std::size_t min_tile_fills = policy == TileBackendPolicy::prefer_dx12 ? 1 : 32;
    const std::size_t min_tile_scopes = policy == TileBackendPolicy::prefer_dx12 ? 1 : 16;
    passes.erase(std::remove_if(passes.begin(), passes.end(), [&](const TileDx12Pass& item) {
        return item.fills < min_tile_fills && item.scopes < min_tile_scopes;
    }), passes.end());

    if (passes.size() > MAX_DX12_PASSES_PER_TILE) {
        std::nth_element(passes.begin(), passes.begin() + MAX_DX12_PASSES_PER_TILE, passes.end(),
            [](const TileDx12Pass& a, const TileDx12Pass& b) {
                const auto sa = a.fills + 8 * a.scopes;
                const auto sb = b.fills + 8 * b.scopes;
                return sa != sb ? sa > sb : a.plan_first < b.plan_first;
            });
        passes.resize(MAX_DX12_PASSES_PER_TILE);
        std::sort(passes.begin(), passes.end(), [](const TileDx12Pass& a, const TileDx12Pass& b) {
            return a.plan_first < b.plan_first;
        });
    }
    return passes;
}

// Legacy fallback single-pass selector used when D3D11On12 SharedD3D12 is disabled.
inline Dx12Pass plan_dx12_pass(const Scene& scene, const TilePlan& plan, TileBackendPolicy policy) noexcept {
    Dx12Pass best;
    const bool advanced = policy == TileBackendPolicy::prefer_dx12 && dx12_experimental_paint();
    const bool lum_mask = advanced;
    const auto dx_plan = plan_dx12_page(scene, policy);
    if (dx_plan.valid && !dx_plan.spans.empty()) {
        std::size_t p = 0;
        const std::size_t plan_count = plan.commands.size();
        std::size_t best_score = 0;
        for (const auto& span : dx_plan.spans) {
            while (p < plan_count && plan.commands[p] < span.scene_begin) ++p;
            const std::size_t p_first = p;
            std::size_t fills = 0, scopes = 0;
            while (p < plan_count && plan.commands[p] < span.scene_end) {
                const auto idx = plan.commands[p];
                const auto& cmd = scene.data->commands[idx].command;
                const auto type = cmd.type;
                if (dx12_detail::is_dx12_fill(cmd, advanced) && idx != 0) ++fills;
                if ((type == SPDF_D2D_SCENE_CLIP_GROUP_PUSH || type == SPDF_D2D_SCENE_COMPOSITE_PUSH) &&
                        !(scene.replay->replay_roles[idx] & (Scene::SimpleOpen | Scene::Noop))) ++scopes;
                ++p;
            }
            if (p > p_first && (fills > 0 || span.is_full_page)) {
                const auto score = fills + 8 * scopes;
                const bool eligible = policy == TileBackendPolicy::prefer_dx12
                    ? fills >= 1 : (fills >= (policy == TileBackendPolicy::automatic ? DX12_MIN_FILLS : 16) || scopes >= 12);
                if (eligible && score > best_score) {
                    best = {p_first, p};
                    best_score = score;
                }
            }
        }
        (void)lum_mask;
        return best;
    }
    return best;
}

bool dx12_transform_supported(const SpdfD2DTransform& transform, float dpi,
                              TileBackendPolicy policy) noexcept {
    if (!std::isfinite(transform.m11) || !std::isfinite(transform.m12) ||
            !std::isfinite(transform.m21) || !std::isfinite(transform.m22) ||
            !std::isfinite(transform.dx) || !std::isfinite(transform.dy) ||
            dpi <= 0.0f || !std::isfinite(dpi)) {
        return false;
    }
    const auto det = transform.m11 * transform.m22 - transform.m12 * transform.m21;
    if (!std::isfinite(det) || std::fabs(det) <= 1e-12f) return false;
    const auto scale = std::sqrt(std::fabs(det)) * dpi / 96.0f;
    // This is the physical page transform, not a raster allocation scale.
    // Match MAX_PAGE_SCALE in the Rust renderer (3200% at up to 576 DPI).
    const auto max_scale = policy == TileBackendPolicy::automatic ? 3.f : 256.f;
    if (scale < .01f || scale > max_scale) return false;
    if (dx12_tile_api().page_render_affine != nullptr) {
        const float dot = transform.m11 * transform.m21 + transform.m12 * transform.m22;
        const float norm = (std::max)(
            transform.m11 * transform.m11 + transform.m12 * transform.m12,
            transform.m21 * transform.m21 + transform.m22 * transform.m22);
        return std::fabs(dot) <= 1e-4f * (std::max)(norm, 1.0f);
    }
    return transform.m12 == 0 && transform.m21 == 0 && transform.m11 == transform.m22;
}

class Dx12TileRenderer {
public:
    ~Dx12TileRenderer() { reset(); }
    Dx12TileRenderer() = default;
    Dx12TileRenderer(const Dx12TileRenderer&) = delete;
    Dx12TileRenderer& operator=(const Dx12TileRenderer&) = delete;

    HRESULT draw(Surface& surface, const Scene& scene, const TilePlan& plan, const Dx12Pass& pass,
                 const SpdfD2DTransform& local, float dpi, UINT32 width, UINT32 height,
                 ID2D1Bitmap1** bitmap,
                 std::shared_ptr<leaflet_d3d12::SharedTileSlot>* out_slot = nullptr) noexcept {
        if (out_slot) out_slot->reset();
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
        if (end <= first || end - first > MAX_DX12_PAGE_COMMANDS) return bytes;
        const auto total = static_cast<std::uint32_t>(end - first);
        const auto* hdr = reinterpret_cast<const std::uint8_t*>(&total);
        bytes.insert(bytes.end(), hdr, hdr + sizeof(total));
        if (!dx12_detail::append_dx12_commands(scene, plan.commands.data() + first, end - first, bytes)) {
            return {};
        }
        return bytes;
    }

    void* handle_ = nullptr;
    UINT32 width_ = 0, height_ = 0;
    std::vector<std::uint32_t> commands_;
    bool opaque_paper_ = false;
    bool unavailable_ = false;
};

class Dx12PageRenderer {
public:
    ~Dx12PageRenderer() { reset(); }
    Dx12PageRenderer() = default;
    Dx12PageRenderer(const Dx12PageRenderer&) = delete;
    Dx12PageRenderer& operator=(const Dx12PageRenderer&) = delete;

    void reset() noexcept {
        if (page_handle_ && dx12_tile_api().page_close) {
            dx12_tile_api().page_close(std::exchange(page_handle_, nullptr));
        }
        identity_.reset();
        spans_.clear();
        unavailable_ = false;
    }

    bool prepare(const leaflet_d3d12::SharedD3D12Context& d3d12, const Scene& scene,
                 const Dx12PagePlan& plan) noexcept {
        if (!plan.valid || plan.spans.empty()) return false;
        const auto& api = dx12_tile_api();
        if (!api.page_open || !api.page_render_direct || !api.page_close) return false;
        if (page_handle_ && identity_.lock() == scene.identity) {
            return !unavailable_;
        }
        reset();
        try {
            auto bytes = encode_spans(scene, plan.spans);
            if (bytes.empty()) {
                unavailable_ = true;
                return false;
            }
            const auto& cache = scene.scratch_cache;
            const wchar_t* root = cache ? cache->root.c_str() : nullptr;
            const std::size_t root_len = cache ? cache->root.size() : 0;
            const std::uint64_t budget = cache ? cache->budget : 0;
            page_handle_ = api.page_open(
                bytes.data(), bytes.size(),
                d3d12.adapter_luid.LowPart, d3d12.adapter_luid.HighPart,
                root, root_len, budget);
            if (!page_handle_) {
                unavailable_ = true;
                return false;
            }
            identity_ = scene.identity;
            spans_ = plan.spans;
            return true;
        } catch (const std::bad_alloc&) {
            reset();
            unavailable_ = true;
            return false;
        }
    }

    bool ready_for(const std::shared_ptr<char>& id) const noexcept {
        return page_handle_ && !unavailable_ && identity_.lock() == id;
    }

    bool render_pass_affine(
        leaflet_d3d12::SharedD3D12Context& d3d12,
        const TileDx12Pass& pass,
        const SpdfD2DTransform& local,
        float dpi,
        UINT32 width,
        UINT32 height,
        const std::shared_ptr<leaflet_d3d12::SharedTileSlot>& slot) noexcept {
        if (!page_handle_ || unavailable_ || !slot || !slot->d3d12_resource) return false;
        const auto& api = dx12_tile_api();
        std::int32_t rc = -1;
        if (api.page_render_affine) {
            const float to_px = dpi / 96.0f;
            rc = api.page_render_affine(
                page_handle_,
                pass.dx12_begin,
                pass.dx12_end,
                pass.sample_mode,
                width,
                height,
                local.m11 * to_px,
                local.m12 * to_px,
                local.m21 * to_px,
                local.m22 * to_px,
                local.dx * to_px,
                local.dy * to_px,
                pass.clear_background,
                slot->d3d12_resource.Get(),
                d3d12.graphics_fence.Get(),
                slot->graphics_fence_value,
                &slot->copy_fence_value);
        } else {
            const auto scale = local.m11 * dpi / 96.0f;
            const auto left = -local.dx / local.m11;
            const auto top = -local.dy / local.m22;
            rc = api.page_render_direct(
                page_handle_,
                pass.dx12_begin,
                pass.dx12_end,
                pass.sample_mode,
                width,
                height,
                scale,
                left,
                top,
                pass.clear_background,
                slot->d3d12_resource.Get(),
                d3d12.graphics_fence.Get(),
                slot->graphics_fence_value,
                &slot->copy_fence_value);
        }
        if (rc != 0) {
            return false;
        }
        return true;
    }

    bool render_pass(
        leaflet_d3d12::SharedD3D12Context& d3d12,
        const TileDx12Pass& pass,
        float scale,
        float left,
        float top,
        UINT32 width,
        UINT32 height,
        const std::shared_ptr<leaflet_d3d12::SharedTileSlot>& slot) noexcept {
        if (!page_handle_ || unavailable_ || !slot || !slot->d3d12_resource) return false;
        const auto& api = dx12_tile_api();
        const auto rc = api.page_render_direct(
            page_handle_,
            pass.dx12_begin,
            pass.dx12_end,
            pass.sample_mode,
            width,
            height,
            scale,
            left,
            top,
            pass.clear_background,
            slot->d3d12_resource.Get(),
            d3d12.graphics_fence.Get(),
            slot->graphics_fence_value,
            &slot->copy_fence_value);
        if (rc != 0) {
            return false;
        }
        return true;
    }

    struct BatchRenderItem {
        TileDx12Pass pass{};
        SpdfD2DTransform local{};
        float dpi = 96.0f;
        UINT32 width = 0;
        UINT32 height = 0;
        std::shared_ptr<leaflet_d3d12::SharedTileSlot> slot;
    };

    bool render_batch_affine(
        leaflet_d3d12::SharedD3D12Context& d3d12,
        const BatchRenderItem* items,
        std::size_t count) noexcept {
        if (count == 0) return true;
        if (!page_handle_ || unavailable_) return false;
        if (count == 1) {
            return render_pass_affine(
                d3d12, items[0].pass, items[0].local, items[0].dpi,
                items[0].width, items[0].height, items[0].slot);
        }
        const auto& api = dx12_tile_api();
        if (!api.page_render_batch_affine) {
            for (std::size_t i = 0; i < count; ++i) {
                if (!render_pass_affine(
                        d3d12, items[i].pass, items[i].local, items[i].dpi,
                        items[i].width, items[i].height, items[i].slot)) {
                    return false;
                }
            }
            return true;
        }
        try {
            std::vector<Dx12TileApi::BatchTileDesc> descs(count);
            for (std::size_t i = 0; i < count; ++i) {
                const auto& item = items[i];
                if (!item.slot || !item.slot->d3d12_resource) return false;
                const float to_px = item.dpi / 96.0f;
                descs[i].cmd_start = item.pass.dx12_begin;
                descs[i].cmd_end = item.pass.dx12_end;
                descs[i].sample_compositing = item.pass.sample_mode;
                descs[i].width = item.width;
                descs[i].height = item.height;
                descs[i].m11 = item.local.m11 * to_px;
                descs[i].m12 = item.local.m12 * to_px;
                descs[i].m21 = item.local.m21 * to_px;
                descs[i].m22 = item.local.m22 * to_px;
                descs[i].dx = item.local.dx * to_px;
                descs[i].dy = item.local.dy * to_px;
                descs[i].background = item.pass.clear_background;
                descs[i].texture = item.slot->d3d12_resource.Get();
                descs[i].wait_graphics_value = item.slot->graphics_fence_value;
            }
            std::uint64_t batch_copy_fence = 0;
            const auto rc = api.page_render_batch_affine(
                page_handle_,
                descs.data(),
                descs.size(),
                d3d12.graphics_fence.Get(),
                &batch_copy_fence);
            if (rc != 0) return false;
            for (std::size_t i = 0; i < count; ++i) {
                items[i].slot->copy_fence_value = batch_copy_fence;
            }
            return true;
        } catch (...) {
            return false;
        }
    }

private:
    void* page_handle_ = nullptr;
    std::weak_ptr<char> identity_;
    std::vector<Dx12PageSpan> spans_;
    bool unavailable_ = false;
};

struct SharedDx12Page {
    std::mutex mutex;
    Dx12PagePlan plan;
    Dx12PageRenderer renderer;
    bool planned = false;
};

inline std::shared_ptr<SharedDx12Page> get_shared_dx12_page(const Scene& scene) noexcept {
    if (!scene.data) return nullptr;
    std::lock_guard<std::mutex> lock(scene.data->dx12_page_mutex);
    if (!scene.data->dx12_page) {
        try {
            scene.data->dx12_page = std::make_shared<SharedDx12Page>();
        } catch (...) {
            return nullptr;
        }
    }
    return std::static_pointer_cast<SharedDx12Page>(scene.data->dx12_page);
}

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
                         LUID adapter, UINT32 width, UINT32 height, ID2D1Bitmap1** bitmap,
                         std::shared_ptr<leaflet_d3d12::SharedTileSlot>* out_slot = nullptr) noexcept {
    if (out_slot) out_slot->reset();
    const auto& api = dx12_tile_api();
    if (!api.raster_cached || !api.raster_cached(cache.root.c_str(), cache.root.size(),
            cache.budget, key.bytes.data(), key.size, adapter.LowPart, adapter.HighPart)) return false;
    if (const auto& d3d12 = surface.shared_d3d12(); d3d12 && api.load_raster_direct) {
        if (auto slot = d3d12->acquire_tile(
                width, height, surface.storage_dpi(), surface.tile_pool_budget())) {
            const auto loaded = api.load_raster_direct(
                cache.root.c_str(), cache.root.size(), cache.budget,
                key.bytes.data(), key.size, adapter.LowPart, adapter.HighPart,
                width, height, slot->d3d12_resource.Get(),
                d3d12->graphics_fence.Get(), slot->graphics_fence_value, &slot->copy_fence_value);
            if (!loaded) return false;
            if (out_slot) *out_slot = std::move(slot);
            return true;
        }
    }
    if (!api.load_raster) return false;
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
