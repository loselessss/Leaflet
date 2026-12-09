use pyo3::prelude::*;
use std::cell::RefCell;

#[path = "../../../profile_clock.rs"]
mod clock;

#[cfg(windows)]
#[link(name = "kernel32")]
extern "system" {
    fn GetCurrentThread() -> isize;
    fn GetThreadTimes(thread: isize, created: *mut u64, exited: *mut u64,
                      kernel: *mut u64, user: *mut u64) -> i32;
}

fn cpu_ns() -> u64 {
    #[cfg(windows)]
    {
        let (mut created, mut exited, mut kernel, mut user) = (0, 0, 0, 0);
        unsafe { GetThreadTimes(GetCurrentThread(), &mut created, &mut exited,
                                &mut kernel, &mut user) };
        (kernel + user) * 100
    }
    #[cfg(not(windows))]
    { 0 }
}

type Event = (&'static str, u64, u64, u64);
thread_local! {
    static EVENTS: RefCell<Option<Vec<Event>>> = const { RefCell::new(None) };
}

pub struct Span(Option<(&'static str, u64, u64)>);

impl Span {
    pub fn new(name: &'static str) -> Self {
        Self(EVENTS.with(|slot| slot.borrow().is_some())
             .then(|| (name, clock::now_ns(), cpu_ns())))
    }
}

impl Drop for Span {
    fn drop(&mut self) {
        if let Some((name, start, cpu)) = self.0 {
            let end = clock::now_ns();
            let cpu = cpu_ns().saturating_sub(cpu);
            EVENTS.with(|slot| {
                if let Some(events) = slot.borrow_mut().as_mut() {
                    if events.len() < 16384 { events.push((name, start, end, cpu)); }
                }
            });
        }
    }
}

#[pyfunction]
pub fn reader_trace_begin() {
    EVENTS.with(|slot| *slot.borrow_mut() = Some(Vec::new()));
}

#[pyfunction]
pub fn reader_trace_end() -> Vec<Event> {
    EVENTS.with(|slot| slot.borrow_mut().take().unwrap_or_default())
}
