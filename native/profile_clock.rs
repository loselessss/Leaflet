#[cfg(windows)]
#[link(name = "kernel32")]
extern "system" {
    #[allow(dead_code)]
    fn QueryPerformanceCounter(value: *mut i64) -> i32;
    fn QueryPerformanceFrequency(value: *mut i64) -> i32;
}

#[cfg(windows)]
pub fn counter_ns(value: u64) -> u64 {
    static FREQUENCY: std::sync::OnceLock<u64> = std::sync::OnceLock::new();
    let frequency = *FREQUENCY.get_or_init(|| {
        let mut ticks = 0;
        unsafe { QueryPerformanceFrequency(&mut ticks) };
        ticks.max(1) as u64
    });
    (u128::from(value) * 1_000_000_000 / u128::from(frequency)) as u64
}

#[cfg(windows)]
#[allow(dead_code)]
pub fn now_ns() -> u64 {
    let mut value = 0;
    unsafe { QueryPerformanceCounter(&mut value) };
    counter_ns(value as u64)
}

#[cfg(not(windows))]
pub fn now_ns() -> u64 { 0 }
