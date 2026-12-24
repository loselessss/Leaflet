#pragma once

#include <cstring>
#include <windows.h>

namespace spdf_power {

struct PowerStatus {
    bool on_battery = false;
    bool battery_saver = false;
    bool energy_saver = false;
    bool efficiency_overlay = false;
};

inline bool is_best_power_efficiency_overlay() noexcept {
    using PowerGetEffectiveOverlaySchemeFn = DWORD(WINAPI*)(GUID*);
    static const auto fn = []() noexcept -> PowerGetEffectiveOverlaySchemeFn {
        HMODULE mod = GetModuleHandleW(L"powrprof.dll");
        if (!mod) {
            mod = LoadLibraryW(L"powrprof.dll");
        }
        if (!mod) {
            return nullptr;
        }
        const FARPROC proc = GetProcAddress(mod, "PowerGetEffectiveOverlayScheme");
        if (!proc) {
            return nullptr;
        }
        PowerGetEffectiveOverlaySchemeFn typed = nullptr;
        static_assert(sizeof(typed) == sizeof(proc), "Unexpected function pointer size");
        std::memcpy(&typed, &proc, sizeof(typed));
        return typed;
    }();
    if (!fn) {
        return false;
    }
    GUID active{};
    if (fn(&active) != ERROR_SUCCESS) {
        return false;
    }
    // Windows 10/11 "Best Power Efficiency" overlay scheme GUID.
    constexpr GUID kBestPowerEfficiency = {
        0x961cc777u, 0x2547u, 0x4f9du,
        {0x81, 0x74, 0x7d, 0x86, 0x18, 0x1b, 0x8a, 0x7a}
    };
    return std::memcmp(&active, &kBestPowerEfficiency, sizeof(GUID)) == 0;
}

inline PowerStatus query_power_status() noexcept {
    char override_buf[8] = {};
    const DWORD len = GetEnvironmentVariableA("LEAFLET_POWER_SAVER", override_buf, sizeof(override_buf));
    if (len == 1) {
        if (override_buf[0] == '1') {
            return PowerStatus{true, true, true, false};
        }
        if (override_buf[0] == '0') {
            return PowerStatus{false, false, false, false};
        }
    }
    SYSTEM_POWER_STATUS sps{};
    const bool has_sps = (GetSystemPowerStatus(&sps) != 0);
    const bool on_battery = has_sps && (sps.ACLineStatus == 0);
    const bool energy_saver = has_sps && (sps.SystemStatusFlag != 0);
    const bool efficiency_overlay = is_best_power_efficiency_overlay();
    const bool battery_saver = energy_saver || efficiency_overlay;
    return PowerStatus{on_battery, battery_saver, energy_saver, efficiency_overlay};
}

inline bool is_on_battery() noexcept {
    return query_power_status().on_battery;
}

inline bool prefer_minimum_power_gpu() noexcept {
    const PowerStatus st = query_power_status();
    return st.on_battery || st.battery_saver;
}

inline bool is_battery_saver_active() noexcept {
    return query_power_status().battery_saver;
}

namespace detail {

struct PowerThrottlingStateCompat {
    ULONG version;
    ULONG control_mask;
    ULONG state_mask;
};

constexpr ULONG kPowerThrottlingCurrentVersion = 1;
constexpr ULONG kPowerThrottlingExecutionSpeed = 0x1;
constexpr int kProcessPowerThrottlingClass = 4;
constexpr int kThreadPowerThrottlingClass = 3;

} // namespace detail

inline bool apply_process_eco_qos(HANDLE process, bool enable) noexcept {
    if (!process) {
        return false;
    }
    using SetProcessInformationFn = BOOL(WINAPI*)(HANDLE, int, LPVOID, DWORD);
    static const auto fn = []() noexcept -> SetProcessInformationFn {
        HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
        if (!k32) {
            return nullptr;
        }
        const FARPROC proc = GetProcAddress(k32, "SetProcessInformation");
        if (!proc) {
            return nullptr;
        }
        SetProcessInformationFn typed = nullptr;
        static_assert(sizeof(typed) == sizeof(proc), "Unexpected function pointer size");
        memcpy(&typed, &proc, sizeof(typed));
        return typed;
    }();
    if (!fn) {
        return false;
    }
    detail::PowerThrottlingStateCompat state{};
    state.version = detail::kPowerThrottlingCurrentVersion;
    state.control_mask = detail::kPowerThrottlingExecutionSpeed;
    state.state_mask = enable ? detail::kPowerThrottlingExecutionSpeed : 0;
    return fn(process, detail::kProcessPowerThrottlingClass, &state, sizeof(state)) != 0;
}

inline bool apply_thread_eco_qos(HANDLE thread, bool enable) noexcept {
    if (!thread) {
        return false;
    }
    using SetThreadInformationFn = BOOL(WINAPI*)(HANDLE, int, LPVOID, DWORD);
    static const auto fn = []() noexcept -> SetThreadInformationFn {
        HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
        if (!k32) {
            return nullptr;
        }
        const FARPROC proc = GetProcAddress(k32, "SetThreadInformation");
        if (!proc) {
            return nullptr;
        }
        SetThreadInformationFn typed = nullptr;
        static_assert(sizeof(typed) == sizeof(proc), "Unexpected function pointer size");
        memcpy(&typed, &proc, sizeof(typed));
        return typed;
    }();
    if (!fn) {
        return false;
    }
    detail::PowerThrottlingStateCompat state{};
    state.version = detail::kPowerThrottlingCurrentVersion;
    state.control_mask = detail::kPowerThrottlingExecutionSpeed;
    state.state_mask = enable ? detail::kPowerThrottlingExecutionSpeed : 0;
    return fn(thread, detail::kThreadPowerThrottlingClass, &state, sizeof(state)) != 0;
}

} // namespace spdf_power
