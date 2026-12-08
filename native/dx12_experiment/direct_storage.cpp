#include <windows.h>
#include <d3d12.h>
#include <dstorage.h>
#include <wrl/client.h>
#include <cstdio>
#include <new>

using Microsoft::WRL::ComPtr;

namespace {
using GetFactory = HRESULT (WINAPI*)(REFIID, void**);

bool failed(HRESULT result, const char* operation) noexcept {
    wchar_t trace[2]{};
    if (FAILED(result) && GetEnvironmentVariableW(L"LEAFLET_DIRECT_STORAGE_TRACE", trace, 2) == 1 && trace[0] == L'1')
        std::fprintf(stderr, "Leaflet DirectStorage %s failed (0x%08lx)\n", operation, static_cast<unsigned long>(result));
    return FAILED(result);
}

GetFactory factory_entry() noexcept {
    static const auto entry = []() -> GetFactory {
        HMODULE self = nullptr;
        wchar_t path[MAX_PATH]{};
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(&factory_entry), &self)) return nullptr;
        const auto length = GetModuleFileNameW(self, path, MAX_PATH);
        if (!length || length == MAX_PATH) return nullptr;
        auto* slash = wcsrchr(path, L'\\');
        constexpr wchar_t name[] = L"dstorage.dll";
        constexpr wchar_t core[] = L"dstoragecore.dll";
        if (!slash || path + MAX_PATH - slash - 1 < sizeof(core) / sizeof(*core)) return nullptr;
        constexpr auto flags = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32;
        // The host executable (Python or the frozen launcher) can be elsewhere.
        // Preload the matching core so the API loader finds the bundled SDK.
        memcpy(slash + 1, core, sizeof(core));
        if (!LoadLibraryExW(path, nullptr, flags)) {
            failed(HRESULT_FROM_WIN32(GetLastError()), "load core DLL");
            return nullptr;
        }
        memcpy(slash + 1, name, sizeof(name));
        const auto runtime = LoadLibraryExW(path, nullptr, flags);
        if (!runtime) { failed(HRESULT_FROM_WIN32(GetLastError()), "load DLL"); return nullptr; }
        const auto address = GetProcAddress(runtime, "DStorageGetFactory");
        GetFactory result = nullptr;
        static_assert(sizeof(result) == sizeof(address));
        memcpy(&result, &address, sizeof(result));
        return result;
    }();
    return entry;
}

struct StorageQueue {
    ComPtr<IDStorageFactory> factory;
    ComPtr<IDStorageQueue> queue;
    ComPtr<IDStorageStatusArray> status;
    ComPtr<ID3D12Fence> fence;
    // Retain these across a timeout while the runtime can still write.
    ComPtr<IDStorageFile> file;
    ComPtr<ID3D12Resource> destination;
    HANDLE event = nullptr;
    UINT64 serial = 0;

    ~StorageQueue() {
        if (queue) queue->Close();
        if (event) CloseHandle(event);
    }
};
}

extern "C" void* leaflet_storage_create(ID3D12Device* device) noexcept {
    const auto get_factory = factory_entry();
    if (!get_factory) return nullptr;
    auto* state = new (std::nothrow) StorageQueue;
    if (!state) return nullptr;
    DSTORAGE_QUEUE_DESC desc{};
    desc.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
    desc.Capacity = DSTORAGE_MIN_QUEUE_CAPACITY;
    desc.Priority = DSTORAGE_PRIORITY_NORMAL;
    desc.Name = "Leaflet scratch";
    desc.Device = device;
    state->event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!state->event || failed(get_factory(IID_PPV_ARGS(&state->factory)), "factory") ||
            failed(state->factory->CreateQueue(&desc, IID_PPV_ARGS(&state->queue)), "create queue") ||
            failed(state->factory->CreateStatusArray(1, nullptr, IID_PPV_ARGS(&state->status)), "status array") ||
            failed(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&state->fence)), "fence")) {
        delete state;
        return nullptr;
    }
    return state;
}

extern "C" void leaflet_storage_destroy(void* state) noexcept {
    delete static_cast<StorageQueue*>(state);
}

extern "C" int leaflet_storage_read(void* queue, const wchar_t* path, UINT64 offset,
                                    UINT32 size, ID3D12Resource* buffer) noexcept {
    auto& state = *static_cast<StorageQueue*>(queue);
    const auto completed = state.fence->GetCompletedValue();
    if (completed == UINT64_MAX || completed < state.serial) return 0;
    state.file.Reset();
    state.destination.Reset();
    if (failed(state.factory->OpenFile(path, IID_PPV_ARGS(&state.file)), "open file")) return 0;
    state.destination = buffer;
    ResetEvent(state.event);
    const auto serial = state.serial + 1;
    if (FAILED(state.fence->SetEventOnCompletion(serial, state.event))) return 0;
    state.serial = serial;
    DSTORAGE_REQUEST request{};
    request.Options.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
    request.Options.DestinationType = DSTORAGE_REQUEST_DESTINATION_BUFFER;
    request.Source.File = {state.file.Get(), offset, size};
    request.Destination.Buffer = {buffer, 0, size};
    request.UncompressedSize = size;
    request.CancellationTag = serial;
    state.queue->EnqueueRequest(&request);
    state.queue->EnqueueStatus(state.status.Get(), 0);
    state.queue->EnqueueSignal(state.fence.Get(), serial);
    state.queue->Submit();
    if (WaitForSingleObject(state.event, 25) != WAIT_OBJECT_0) {
        state.queue->CancelRequestsWithTag(UINT64_MAX, serial);
        return 0;
    }
    const auto fence_value = state.fence->GetCompletedValue();
    const bool ok = fence_value >= serial && fence_value != UINT64_MAX &&
        !failed(state.status->GetHResult(0), "read");
    state.destination.Reset();
    state.file.Reset();
    return ok ? 1 : 0;
}
