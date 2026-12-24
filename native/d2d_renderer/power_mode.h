#pragma once

#include <windows.h>

namespace spdf_power {

struct PowerStatus {
    bool on_battery = false;
    bool battery_saver = false;
};

inline PowerStatus query_power_status() noexcept {
    char override_buf[8] = {};
    const DWORD len = GetEnvironmentVariableA("LEAFLET_POWER_SAVER", override_buf, sizeof(override_buf));
    if (len == 1) {
        if (override_buf[0] == '1') {
            return PowerStatus{true, true};
        }
        if (override_buf[0] == '0') {
            return PowerStatus{false, false};
        }
    }
    SYSTEM_POWER_STATUS sps{};
    if (!GetSystemPowerStatus(&sps)) {
        return PowerStatus{};
    }
    const bool on_battery = (sps.ACLineStatus == 0);
    const bool battery_saver = (sps.SystemStatusFlag != 0);
    return PowerStatus{on_battery, battery_saver};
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
