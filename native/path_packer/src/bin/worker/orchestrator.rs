use super::{windows, Args, Instant};
use _path_packer::scene_compiler::{
    native_input::{NativeSceneBuilder, StagedGeometryGroups},
    RustCompiledScene,
};
use std::{
    collections::{BTreeMap, VecDeque},
    sync::{mpsc, Arc, Condvar, Mutex, OnceLock},
    time::Duration,
};

const MIB: usize = 1024 * 1024;
const REQUEST: usize = 56;
#[repr(C)]
struct MemoryStatus {
    length: u32,
    load: u32,
    total: u64,
    available: u64,
    page_total: u64,
    page_available: u64,
    virtual_total: u64,
    virtual_available: u64,
    extended: u64,
}
#[link(name = "kernel32")]
extern "system" {
    fn GlobalMemoryStatusEx(status: *mut MemoryStatus) -> i32;
}
fn memory_allowance() -> usize {
    let mut status = MemoryStatus {
        length: std::mem::size_of::<MemoryStatus>() as u32,
        load: 0,
        total: 0,
        available: 0,
        page_total: 0,
        page_available: 0,
        virtual_total: 0,
        virtual_available: 0,
        extended: 0,
    };
    if unsafe { GlobalMemoryStatusEx(&mut status) } == 0 {
        return 128 * MIB;
    }
    (status.available as usize / 8).clamp(64 * MIB, 512 * MIB)
}
// Large captured pages can now reuse their records without reopening the PDF.
// Keep mixed vector/image pages at four lanes to limit raster contention.
fn suitable<'a>(selected: impl ExactSizeIterator<Item = &'a [u8]>) -> bool {
    let records = selected.len();
    let mut images = 0;
    let mut pixels = 0u64;
    for record in selected {
        if matches!(u32_at(record, 0), 9..=11) {
            let dims = u32_at(record, 4);
            images += 1;
            pixels += u64::from(dims & 65535) * u64::from(dims >> 16);
        }
    }
    (records <= 4096 && pixels >= 20_000_000)
        || ((8192..=65536).contains(&records) && images >= 64 && pixels >= 2_000_000)
}

type Work = Box<dyn FnOnce() + Send>;
struct Queued {
    priority: u8,
    foreground: Option<std::path::PathBuf>,
    work: Work,
}
struct State {
    queue: VecDeque<Queued>,
    reserved: usize,
}
struct Pool {
    state: Mutex<State>,
    changed: Condvar,
    capacity: usize,
    workers: usize,
}
struct Reservation {
    pool: Arc<Pool>,
    bytes: usize,
}
impl Drop for Reservation {
    fn drop(&mut self) {
        let mut state = self.pool.state.lock().unwrap();
        state.reserved -= self.bytes;
        self.pool.changed.notify_all();
    }
}
impl Pool {
    fn new(workers: usize, capacity: usize) -> Arc<Self> {
        let pool = Arc::new(Self {
            state: Mutex::new(State {
                queue: VecDeque::new(),
                reserved: 0,
            }),
            changed: Condvar::new(),
            capacity,
            workers,
        });
        for index in 0..workers {
            let shared = Arc::clone(&pool);
            std::thread::Builder::new()
                .name(format!("scene-render-{index}"))
                .spawn(move || loop {
                    let work = {
                        let mut state = shared.state.lock().unwrap();
                        while state.queue.is_empty() {
                            state = shared.changed.wait(state).unwrap();
                        }
                        let index = state
                            .queue
                            .iter()
                            .position(|job| {
                                job.priority == 0
                                    || job.foreground.as_ref().is_some_and(|path| path.exists())
                            })
                            .unwrap_or(0);
                        state.queue.remove(index).unwrap().work
                    };
                    // A request error must leave the shared pool available.
                    let _ = std::panic::catch_unwind(std::panic::AssertUnwindSafe(work));
                })
                .expect("cannot create renderer worker");
        }
        pool
    }
    fn try_reserve(self: &Arc<Self>, bytes: usize) -> Option<Reservation> {
        let bytes = bytes.clamp(1, self.capacity);
        let mut state = self.state.lock().unwrap();
        if state.reserved + bytes > self.capacity.min(memory_allowance()) {
            return None;
        }
        state.reserved += bytes;
        Some(Reservation {
            pool: Arc::clone(self),
            bytes,
        })
    }
    fn submit(&self, priority: u8, foreground: Option<std::path::PathBuf>, work: Work) {
        self.state.lock().unwrap().queue.push_back(Queued {
            priority,
            foreground,
            work,
        });
        self.changed.notify_one();
    }
}
fn pool() -> &'static Arc<Pool> {
    static POOL: OnceLock<Arc<Pool>> = OnceLock::new();
    POOL.get_or_init(|| {
        let count = std::env::var("LEAFLET_PREPARE_WORKERS")
            .ok()
            .and_then(|s| s.parse().ok())
            .filter(|n| matches!(n, 4 | 8))
            .unwrap_or(8);
        Pool::new(
            count.min(std::thread::available_parallelism().map_or(1, |n| n.get())),
            memory_allowance(),
        )
    })
}
pub fn prepare_default_color(native: &Arc<windows::Native>, args: &Args) {
    if args.priority != 0
        || args.prepare_workers < 2
        || args.viewport.is_some()
        || args.scale != 1.0
        || std::env::var("MUPDF_MT").as_deref() == Ok("0")
        || std::thread::available_parallelism().map_or(1, |cores| cores.get()) < 2
        || !native.schedule_default_color()
    {
        return;
    }
    let native = Arc::clone(native);
    pool().submit(
        args.priority,
        None,
        Box::new(move || native.warm_default_color()),
    );
}
#[derive(Clone)]
struct Task {
    start: usize,
    end: usize,
    bytes: usize,
    raster: bool,
}
fn u32_at(data: &[u8], at: usize) -> u32 {
    u32::from_le_bytes(data[at..at + 4].try_into().unwrap())
}

pub fn prefer_direct_first_frame(plan: &[u8], metadata: &[u8]) -> bool {
    if plan.len() / REQUEST > 2_048 {
        return false;
    }
    let mut image_pixels = 0u64;
    for request in plan.chunks_exact(REQUEST) {
        let mode = u32_at(request, 0);
        let offset = u32_at(request, 4) as usize * 48;
        let kind = u32_at(metadata, offset);
        let flags = u32_at(metadata, offset + 4);
        match (mode, kind) {
            // An ordinary GPU image is inexpensive only while its decoded
            // resource is small. Masks, tile patterns and fallback work wait.
            (5, 9) => {
                image_pixels += u64::from(flags & 65535) * u64::from(flags >> 16);
                if image_pixels > 2_000_000 {
                    return false;
                }
            }
            (0, 15) if flags >> 8 != 0 || flags & 18 != 0 => return false,
            (0, 11 | 13 | 17) => return false,
            (0, _) => {}
            _ => return false,
        }
    }
    true
}

pub fn report_first_frame_route(args: &Args, direct: bool) {
    if args.priority == 0 {
        // The reader polls alongside the scene result. An absent or empty
        // hint is harmless with older workers and while the file is written.
        let hint = if direct { b"g" } else { b"c" };
        let _ = std::fs::write(args.output.with_extension("preview"), hint);
    }
}

fn tasks(plan: &[u8], metadata: &[u8], batch: usize) -> Vec<Task> {
    let mut output = Vec::new();
    let mut first = 0;
    for (index, request) in plan.chunks_exact(REQUEST).enumerate() {
        let record = u32_at(request, 4) as usize;
        let kind = u32_at(metadata, record * 48);
        let raster = u32_at(request, 0) != 0
            || kind == 11
            || (batch != usize::MAX && matches!(kind, 9..=11 | 21));
        if raster || index - first >= batch {
            if first < index {
                output.push(Task {
                    start: first * REQUEST,
                    end: index * REQUEST,
                    bytes: 2 * MIB,
                    raster: false,
                });
            }
            let dims = u32_at(metadata, record * 48 + 4);
            let image = if matches!(kind, 9..=11) {
                (dims as usize & 65535) * (dims as usize >> 16) * 8
            } else {
                0
            };
            let number = |at| f64::from_le_bytes(request[at..at + 8].try_into().unwrap());
            let pixels = ((number(32) - number(16)).max(0.)
                * (number(40) - number(24)).max(0.)
                * number(48).powi(2)
                * 8.)
                .min(512. * MIB as f64) as usize;
            output.push(Task {
                start: index * REQUEST,
                end: (index + 1) * REQUEST,
                bytes: image.max(pixels).max(2 * MIB),
                raster,
            });
            first = index + 1;
        }
    }
    if first * REQUEST < plan.len() {
        output.push(Task {
            start: first * REQUEST,
            end: plan.len(),
            bytes: 2 * MIB,
            raster: false,
        });
    }
    output
}
// Lanes drop before their source, which owns the PDF and normalized records.
struct Page {
    lanes: Vec<Mutex<Option<windows::Job>>>,
    source: Option<windows::CapturedJob>,
}
struct Completed {
    buffer: windows::Buffer,
    _reservation: Reservation,
}

pub fn compile(
    args: &Args,
    start: Instant,
    job: windows::Job,
    plan: Vec<u8>,
) -> Result<RustCompiledScene, String> {
    let metadata = job.metadata()?;
    let parallel = args.prepare_workers > 1
        && (if args.viewport.is_some() {
            // Only the selected records will be materialized for this crop.
            // Offscreen images must not trigger expensive parallel PDF lanes.
            suitable(plan.chunks_exact(REQUEST).map(|request| {
                let offset = u32_at(request, 4) as usize * 48;
                &metadata[offset..offset + 48]
            }))
        } else {
            suitable(metadata.chunks_exact(48))
        })
        && std::env::var("MUPDF_MT").as_deref() != Ok("0");
    let count = if parallel {
        let records = job.metadata()?.len() / 48;
        let record_limit = if records > 4096 { 4 } else { 8 };
        args.prepare_workers.min(pool().workers).min(record_limit)
    } else {
        1
    };
    let tasks = tasks(
        &plan,
        job.metadata()?,
        if count > 1 { 64 } else { usize::MAX },
    );
    let stream_enabled = args.stream_resources && (parallel || job.metadata()?.len() / 48 >= 8192);
    let mut lanes: Vec<_> = (0..count).map(|_| Mutex::new(None)).collect();
    let source = if count > 1 {
        Some(job.captured())
    } else {
        *lanes[0].get_mut().unwrap() = Some(job);
        None
    };
    let page = Arc::new(Page { lanes, source });
    let warm_color = page
        .source
        .as_ref()
        .filter(|source| {
            source.supports_raster_color_warmup()
                && plan.chunks_exact(REQUEST).any(|request| {
                    u32_at(request, 0) == 1 && u32_at(request, 8) > u32_at(request, 4)
                })
        })
        .cloned();
    let plan = Arc::new(plan);
    let cancel = args.cancel.clone();
    let deadline = start + Duration::from_secs_f64(args.timeout);
    let mut color_ready = warm_color.map(|source| {
        let (done, ready) = mpsc::channel();
        let plan = Arc::clone(&plan);
        let cancel = cancel.clone();
        pool().submit(
            args.priority,
            args.cancel
                .as_ref()
                .map(|path| path.with_extension("foreground")),
            Box::new(move || {
                if Instant::now() < deadline && !cancel.as_ref().is_some_and(|path| path.exists()) {
                    source.warm_raster_color(&plan);
                }
                drop(source);
                let _ = done.send(());
            }),
        );
        ready
    });
    let (sender, receiver) = mpsc::channel::<(usize, usize, Result<Completed, String>)>();
    let mut next = 0;
    let mut imported = 0;
    let mut active = 0;
    let mut free: Vec<_> = (0..count).rev().collect();
    let mut ready = BTreeMap::new();
    let mut stream = stream_enabled
        .then(|| std::fs::File::create(args.output.with_extension("resources")))
        .and_then(Result::ok)
        .map(std::io::BufWriter::new);
    let mut groups = StagedGeometryGroups::default();
    let mut resource_cursor = 0;
    let mut command_cursor = 0;
    let mut seen_paths = std::collections::HashSet::new();
    let mut resource_budget = 32 * MIB;
    let mut builder = NativeSceneBuilder::new(args.prepare_workers, args.pack_images);
    let result = (|| {
        while imported < tasks.len() {
            if Instant::now() >= deadline {
                return Err("GPU scene time budget exceeded".into());
            }
            if cancel.as_ref().is_some_and(|path| path.exists()) {
                return Err("GPU scene preparation cancelled".into());
            }
            if color_ready
                .as_ref()
                .is_some_and(|ready| !matches!(ready.try_recv(), Err(mpsc::TryRecvError::Empty)))
            {
                color_ready = None;
            }
            let reserved_lane = usize::from(color_ready.is_some());
            while next < tasks.len() && free.len() > reserved_lane {
                if color_ready.is_some() && tasks[next].raster {
                    break;
                }
                let Some(reservation) = pool().try_reserve(tasks[next].bytes) else {
                    break;
                };
                let lane = free.pop().unwrap();
                let task = tasks[next].clone();
                let page = Arc::clone(&page);
                let plan = Arc::clone(&plan);
                let sender = sender.clone();
                let cancel = cancel.clone();
                let index = next;
                pool().submit(
                    args.priority,
                    args.cancel
                        .as_ref()
                        .map(|path| path.with_extension("foreground")),
                    Box::new(move || {
                        let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                            if Instant::now() >= deadline
                                || cancel.as_ref().is_some_and(|p| p.exists())
                            {
                                return Err("GPU scene preparation cancelled or timed out".into());
                            }
                            let mut slot = page.lanes[lane]
                                .lock()
                                .map_err(|_| "renderer lane poisoned")?;
                            if slot.is_none() {
                                *slot = Some(page.source.as_ref().unwrap().clone_lane()?);
                            }
                            let buffer = slot
                                .as_mut()
                                .unwrap()
                                .materialize(&plan[task.start..task.end])?;
                            Ok(Completed {
                                buffer,
                                _reservation: reservation,
                            })
                        }))
                        .unwrap_or_else(|_| Err("GPU preparation lane panicked".into()));
                        drop(page);
                        let _ = sender.send((index, lane, result));
                    }),
                );
                next += 1;
                active += 1;
            }
            match receiver.recv_timeout(Duration::from_millis(2)) {
                Ok((index, lane, result)) => {
                    active -= 1;
                    free.push(lane);
                    ready.insert(index, result?);
                    // Only consecutive completed records can enter the importer.
                    // Import/packing overlaps decoding of the other objects.
                    while let Some(completed) = ready.remove(&imported) {
                        builder
                            .append(completed.buffer.bytes()?)
                            .map_err(|e| e.to_string())?;
                        if let Some(writer) = stream.as_mut() {
                            if builder
                                .stage_resources(
                                    &mut resource_cursor,
                                    &mut command_cursor,
                                    &mut seen_paths,
                                    &mut resource_budget,
                                    writer,
                                )
                                .and_then(|()| {
                                    builder.stage_groups(
                                        &mut groups,
                                        false,
                                        &mut resource_budget,
                                        writer,
                                    )
                                })
                                .is_err()
                            {
                                stream = None;
                            }
                        }
                        imported += 1;
                    }
                }
                Err(mpsc::RecvTimeoutError::Timeout) => {}
                Err(_) => return Err("GPU renderer pool stopped".into()),
            }
        }
        if let Some(writer) = stream.as_mut() {
            let _ = builder.stage_groups(&mut groups, true, &mut resource_budget, writer);
        }
        drop(page);
        builder
            .finish_scheduled(args.prepare_workers.min(pool().workers), |batches| {
                let (sender, receiver) = mpsc::channel();
                let expected = batches.len();
                for batch in batches {
                    let sender = sender.clone();
                    pool().submit(
                        args.priority,
                        args.cancel.as_ref().map(|p| p.with_extension("foreground")),
                        Box::new(move || {
                            let result =
                                std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                                    batch.run()
                                }))
                                .unwrap_or_else(|_| Err("path preparation worker panicked".into()));
                            let _ = sender.send(result);
                        }),
                    );
                }
                drop(sender);
                let results = receiver.into_iter().collect::<Result<Vec<_>, _>>()?;
                if results.len() != expected {
                    return Err("path preparation worker stopped".into());
                }
                Ok(results)
            })
            .map_err(|e| e.to_string())
    })();
    // Drain submitted work before acknowledging cancellation or touching files.
    // Ready buffers and all memory reservations drop on every error path.
    while active > 0 {
        if receiver.recv().is_err() {
            break;
        }
        active -= 1;
    }
    if let Some(ready) = color_ready {
        let _ = ready.recv();
    }
    result
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn first_frame_estimate_counts_gpu_uploads_and_complex_composition() {
        let mut metadata = [0u8; 48];
        let mut plan = [0u8; REQUEST];
        assert!(prefer_direct_first_frame(&plan, &metadata));

        metadata[..4].copy_from_slice(&13u32.to_le_bytes());
        assert!(!prefer_direct_first_frame(&plan, &metadata));
        metadata[..4].copy_from_slice(&9u32.to_le_bytes());
        plan[..4].copy_from_slice(&5u32.to_le_bytes());
        metadata[4..8].copy_from_slice(&(800u32 | 600 << 16).to_le_bytes());
        assert!(prefer_direct_first_frame(&plan, &metadata));
        metadata[4..8].copy_from_slice(&(2_000u32 | 2_000 << 16).to_le_bytes());
        assert!(!prefer_direct_first_frame(&plan, &metadata));
    }

    #[test]
    fn budget_remains_reserved_until_result_is_dropped() {
        let shared = Pool::new(1, 16);
        let lease = shared.try_reserve(16).unwrap();
        assert!(shared.try_reserve(1).is_none());
        drop(lease);
        assert!(shared.try_reserve(16).is_some());
    }
    #[test]
    fn foreground_work_overtakes_queued_background_work() {
        let shared = Pool::new(1, 16);
        let (entered, wait) = mpsc::channel();
        let (release, blocked) = mpsc::channel();
        shared.submit(
            1,
            None,
            Box::new(move || {
                entered.send(()).unwrap();
                blocked.recv().unwrap();
            }),
        );
        wait.recv_timeout(Duration::from_secs(2)).unwrap();
        let (completed, results) = mpsc::channel();
        let background = completed.clone();
        shared.submit(
            1,
            None,
            Box::new(move || {
                background.send(1).unwrap();
            }),
        );
        shared.submit(
            0,
            None,
            Box::new(move || {
                completed.send(0).unwrap();
            }),
        );
        release.send(()).unwrap();
        assert_eq!(results.recv_timeout(Duration::from_secs(2)).unwrap(), 0);
        assert_eq!(results.recv_timeout(Duration::from_secs(2)).unwrap(), 1);
    }
    #[test]
    fn large_mixed_page_can_prepare_independent_objects() {
        let mut metadata = vec![0u8; 8192 * 48];
        for record in metadata.chunks_exact_mut(48).take(64) {
            record[..4].copy_from_slice(&9u32.to_le_bytes());
            record[4..8].copy_from_slice(&(256u32 | (256u32 << 16)).to_le_bytes());
        }
        assert!(suitable(metadata.chunks_exact(48)));
        assert!(!suitable(metadata.chunks_exact(48).take(1)));
        metadata.truncate(4097 * 48);
        assert!(!suitable(metadata.chunks_exact(48)));
    }
    #[test]
    fn image_threshold_and_command_limit() {
        let mut metadata = vec![0u8; 48];
        metadata[..4].copy_from_slice(&11u32.to_le_bytes());
        metadata[4..8].copy_from_slice(&(6000u32 | (4000u32 << 16)).to_le_bytes());
        assert!(suitable(metadata.chunks_exact(48)));
        metadata.resize(4097 * 48, 0);
        assert!(!suitable(metadata.chunks_exact(48)));
    }
}
