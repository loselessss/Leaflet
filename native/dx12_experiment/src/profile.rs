#[path = "../../profile_clock.rs"]
mod clock;

use std::sync::{atomic::{AtomicU64, Ordering}, Mutex};
use windows::Win32::Graphics::Direct3D12::ID3D12CommandQueue;

static CAPTURE: AtomicU64 = AtomicU64::new(0);
type Event = [u64; 3];
static EVENTS: Mutex<Vec<Event>> = Mutex::new(Vec::new());

pub fn capture() -> u64 {
    CAPTURE.load(Ordering::Relaxed)
}

pub unsafe fn record(capture: u64, queue: &ID3D12CommandQueue, frequency: f64, ticks: [u64; 3]) {
    if capture & 1 == 0 { return; }
    let (mut gpu, mut cpu) = (0, 0);
    if queue.GetClockCalibration(&mut gpu, &mut cpu).is_err() { return; }
    let cpu = clock::counter_ns(cpu);
    let time = |tick| {
        let delta = (i128::from(tick) - i128::from(gpu)) as f64 * 1e9 / frequency;
        (i128::from(cpu) + delta as i128).max(0) as u64
    };
    let mut events = EVENTS.lock().unwrap_or_else(|error| error.into_inner());
    if self::capture() == capture && events.len() < 4096 {
        events.push([0, time(ticks[0]), time(ticks[1])]);
        events.push([1, time(ticks[1]), time(ticks[2])]);
    }
}

#[no_mangle]
pub extern "C" fn leaflet_dx12_trace_enable(enable: i32) {
    let mut events = EVENTS.lock().unwrap_or_else(|error| error.into_inner());
    let current = capture();
    CAPTURE.store((current & !1).wrapping_add(2) | u64::from(enable != 0), Ordering::Relaxed);
    if enable != 0 { events.clear(); }
}

#[no_mangle]
pub unsafe extern "C" fn leaflet_dx12_trace_drain(output: *mut Event, capacity: usize) -> usize {
    if output.is_null() || capacity == 0 { return 0; }
    let mut events = EVENTS.lock().unwrap_or_else(|error| error.into_inner());
    let count = capacity.min(events.len());
    std::ptr::copy_nonoverlapping(events.as_ptr(), output, count);
    events.drain(..count);
    count
}
