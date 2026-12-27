use super::{windows, Args, Instant};
#[path = "../../../../profile_clock.rs"]
mod clock;
use _path_packer::scene_compiler::{
    native_input::{NativeSceneBuilder, StagedGeometryGroups},
    RustCompiledScene,
};
use std::{
    cell::Cell,
    cmp::Reverse,
    collections::{BTreeMap, VecDeque},
    sync::{atomic::{AtomicBool, Ordering}, mpsc, Arc, Condvar, Mutex, OnceLock},
    time::Duration,
};

thread_local! {
    static CURRENT_POOL_WORKER: Cell<Option<usize>> = const { Cell::new(None) };
}
fn current_pool_worker() -> Option<usize> {
    CURRENT_POOL_WORKER.with(Cell::get)
}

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
type Work = Box<dyn FnOnce() + Send>;
struct Queued {
    priority: u8,
    preferred_worker: Option<usize>,
    foreground: Option<std::path::PathBuf>,
    work: Work,
}
struct State {
    queue: VecDeque<Queued>,
    reserved: usize,
    worker_busy: Vec<bool>,
    next_turn: usize,
}
struct Pool {
    state: Mutex<State>,
    changed: Condvar,
    capacity: usize,
    workers: usize,
}
struct BusyGuard {
    pool: Arc<Pool>,
    worker_idx: usize,
}
impl Drop for BusyGuard {
    fn drop(&mut self) {
        let mut state = self.pool.state.lock().unwrap();
        if let Some(busy) = state.worker_busy.get_mut(self.worker_idx) {
            *busy = false;
        }
        self.pool.changed.notify_all();
    }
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
    fn is_foreground(job: &Queued) -> bool {
        job.priority == 0 || job.foreground.as_ref().is_some_and(|path| path.exists())
    }
    fn pick_job_for(state: &State, index: usize) -> Option<usize> {
        let can_steal = |pref: Option<usize>| match pref {
            None => true,
            Some(p) => p >= state.worker_busy.len() || state.worker_busy[p],
        };
        for want_fg in [true, false] {
            if let Some(pos) = state.queue.iter().position(|job| {
                Self::is_foreground(job) == want_fg && job.preferred_worker == Some(index)
            }) {
                return Some(pos);
            }
            if let Some(pos) = state.queue.iter().position(|job| {
                Self::is_foreground(job) == want_fg && can_steal(job.preferred_worker)
            }) {
                return Some(pos);
            }
        }
        None
    }
    fn new(workers: usize, capacity: usize) -> Arc<Self> {
        let pool = Arc::new(Self {
            state: Mutex::new(State {
                queue: VecDeque::new(),
                reserved: 0,
                worker_busy: vec![false; workers],
                next_turn: 0,
            }),
            changed: Condvar::new(),
            capacity,
            workers,
        });
        for index in 0..workers {
            let shared = Arc::clone(&pool);
            std::thread::Builder::new()
                .name(format!("scene-render-{index}"))
                .spawn(move || {
                    CURRENT_POOL_WORKER.with(|c| c.set(Some(index)));
                    loop {
                        let work = {
                            let mut state = shared.state.lock().unwrap();
                            let pos = loop {
                                if let Some(pos) = Self::pick_job_for(&state, index) {
                                    break pos;
                                }
                                state = shared.changed.wait(state).unwrap();
                            };
                            if let Some(busy) = state.worker_busy.get_mut(index) {
                                *busy = true;
                            }
                            state.queue.remove(pos).unwrap().work
                        };
                        let _busy = BusyGuard {
                            pool: Arc::clone(&shared),
                            worker_idx: index,
                        };
                        // A request error must leave the shared pool available.
                        let _ = std::panic::catch_unwind(std::panic::AssertUnwindSafe(work));
                    }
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
        let mut state = self.state.lock().unwrap();
        let count = state.worker_busy.len();
        let mut preferred_worker = None;
        if count > 0 {
            let start = state.next_turn % count;
            for off in 0..count {
                let candidate = (start + off) % count;
                if !state.worker_busy[candidate] {
                    preferred_worker = Some(candidate);
                    state.next_turn = (candidate + 1) % count;
                    break;
                }
            }
        }
        state.queue.push_back(Queued {
            priority,
            preferred_worker,
            foreground,
            work,
        });
        self.changed.notify_all();
    }
}
fn pool() -> &'static Arc<Pool> {
    static POOL: OnceLock<Arc<Pool>> = OnceLock::new();
    POOL.get_or_init(|| {
        let count = std::env::var("LEAFLET_PREPARE_WORKERS")
            .ok()
            .and_then(|s| s.parse().ok())
            .filter(|n| (1..=8).contains(n))
            .unwrap_or_else(|| std::thread::available_parallelism().map_or(1, |n| n.get()).min(8));
        Pool::new(count, memory_allowance())
    })
}
pub fn prepare_default_color(native: &Arc<windows::Native>, args: &Args) {
    if args.priority != 0
        || args.prepare_workers < 2
        || args.viewport.is_some()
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
    cost: usize,
    raster: bool,
}
fn u32_at(data: &[u8], at: usize) -> u32 {
    u32::from_le_bytes(data[at..at + 4].try_into().unwrap())
}

fn raster_bytes(request: &[u8], kind: u32, dimensions: u32) -> usize {
    let image = if matches!(kind, 9..=11) {
        u64::from(dimensions & 65535) * u64::from(dimensions >> 16) * 8
    } else {
        0
    };
    let number = |at| f64::from_le_bytes(request[at..at + 8].try_into().unwrap());
    let pixels = (number(32) - number(16)).max(0.)
        * (number(40) - number(24)).max(0.) * number(48).powi(2) * 8.;
    (image as f64).max(pixels).min(512. * MIB as f64) as usize
}

pub struct SceneEstimate {
    pub direct: bool,
    requests: usize,
    raster_requests: usize,
    raster_work: usize,
}

pub fn estimate_scene(plan: &[u8], metadata: &[u8]) -> SceneEstimate {
    let requests = plan.len() / REQUEST;
    let mut estimate = SceneEstimate {
        direct: requests <= 2048,
        requests,
        raster_requests: 0,
        raster_work: 0,
    };
    let mut direct_image_pixels = 0u64;
    for request in plan.chunks_exact(REQUEST) {
        let mode = u32_at(request, 0);
        let offset = u32_at(request, 4) as usize * 48;
        let kind = u32_at(metadata, offset);
        let flags = u32_at(metadata, offset + 4);
        if mode != 0 || matches!(kind, 9..=11 | 21) {
            estimate.raster_requests += 1;
            estimate.raster_work = estimate.raster_work.saturating_add(raster_bytes(request, kind, flags));
        }
        if estimate.direct {
            estimate.direct = match (mode, kind) {
                (5, 9) => {
                    direct_image_pixels += u64::from(flags & 65535) * u64::from(flags >> 16);
                    direct_image_pixels <= 2_000_000
                }
                (0, 15) => flags >> 8 == 0 && flags & 18 == 0,
                (0, 11 | 13 | 17) => false,
                (0, _) => true,
                _ => false,
            };
        }
    }
    estimate
}

impl SceneEstimate {
    fn lanes_for(&self, limit: usize, viewport: bool) -> usize {
        if viewport && self.raster_requests >= 2 && self.raster_work >= 2 * MIB {
            return self.raster_work.div_ceil(2 * MIB).clamp(2, 4)
                .min(self.raster_requests).min(limit);
        }
        self.materialization_workers(limit)
    }

    fn materialization_workers(&self, limit: usize) -> usize {
        if self.raster_requests < 2 || self.raster_work < 8 * MIB {
            return 1;
        }
        let mixed = self.requests >= 8192 && self.raster_requests >= 16;
        self.raster_work.div_ceil(8 * MIB).max(if mixed { 4 } else { 2 })
            .min(self.raster_requests).min(limit)
    }

    pub fn bounds_workers(&self, limit: usize) -> usize {
        self.requests.div_ceil(2048).clamp(1, 4).min(limit)
    }
}

fn is_cancelled(
    cancel: &Option<std::path::PathBuf>,
    cancel_flag: &Option<Arc<AtomicBool>>,
) -> bool {
    cancel_flag.as_ref().is_some_and(|f| f.load(Ordering::Acquire))
        || cancel.as_ref().is_some_and(|p| p.exists())
}

pub fn report_first_frame_route(args: &Args, direct: bool) {
    if args.memory_only {
        return;
    }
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
                    cost: index - first,
                    raster: false,
                });
            }
            let bytes = raster_bytes(request, kind, u32_at(metadata, record * 48 + 4));
            let captured = u32_at(request, 8) as usize - record + 1;
            output.push(Task {
                start: index * REQUEST,
                end: (index + 1) * REQUEST,
                bytes: bytes.max(2 * MIB),
                cost: (bytes / 4096).max(captured),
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
            cost: plan.len() / REQUEST - first,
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
    finished: Option<Instant>,
    timing: Option<(usize, u64, u64)>,
}

fn next_reserved_task<T>(pending: &VecDeque<(usize, T)>, tasks: &[Task], imported: usize) -> usize {
    let Some(&(first, _)) = pending.front() else { return 0; };
    if first == imported {
        return 0;
    }
    let minimum = tasks[first].cost.saturating_mul(4).max(512);
    pending.iter().enumerate()
        .skip(1)
        .filter(|(_, (index, _))| tasks[*index].cost >= minimum)
        .max_by_key(|(_, (index, _))| (tasks[*index].cost, Reverse(*index)))
        .map_or(0, |(position, _)| position)
}

struct FreeLanes(VecDeque<usize>);

impl FreeLanes {
    fn new(count: usize) -> Self {
        Self((0..count).collect())
    }

    fn take(&mut self) -> usize {
        self.0.pop_front().unwrap()
    }

    fn release(&mut self, lane: usize) {
        self.0.push_back(lane);
    }

    fn len(&self) -> usize {
        self.0.len()
    }
}

pub fn compile(
    args: &Args,
    start: Instant,
    job: windows::Job,
    plan: Vec<u8>,
    estimate: SceneEstimate,
) -> Result<RustCompiledScene, String> {
    let metadata = job.metadata()?;
    let parallel = std::env::var("MUPDF_MT").as_deref() != Ok("0");
    let limit = if parallel { args.prepare_workers } else { 1 };
    // Leave more CPU time for Qt and GPU submission on smaller machines during
    // an interaction or a large mixed scene. A larger pool can use more lanes
    // provided the selected requests warrant them.
    let limit = if limit < 8 && (args.viewport.is_some() || estimate.requests > 4096) {
        limit.min(4)
    } else {
        limit
    };
    let mut count = estimate.lanes_for(limit, args.viewport.is_some());
    let mut bounds_workers = estimate.bounds_workers(limit);
    if count > 1 || bounds_workers > 1 {
        let capacity = pool().workers;
        count = count.min(capacity);
        bounds_workers = bounds_workers.min(capacity);
    }
    let tasks = tasks(
        &plan,
        job.metadata()?,
        if count > 1 { 512 } else { usize::MAX },
    );
    let prioritize_layers = count > 1 && args.priority == 0
        && std::env::var("LEAFLET_SCENE_PREP_ORDER").as_deref() == Ok("layer");
    let measure = std::env::var_os("LEAFLET_SCENE_PREP_STATS").is_some();
    let prep_start = Instant::now();
    let stream_enabled = !args.memory_only && args.stream_resources && (count > 1 || metadata.len() / 48 >= 8192);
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
                && (estimate.requests >= 256
                    || plan.chunks_exact(REQUEST).any(|request| u32_at(request, 0) != 0))
        })
        .cloned();
    let plan = Arc::new(plan);
    let cancel = args.cancel.clone();
    let cancel_flag = args.cancel_flag.clone();
    let deadline = start + Duration::from_secs_f64(args.timeout);
    let mut color_ready = warm_color.map(|source| {
        let (done, ready) = mpsc::channel();
        let plan = Arc::clone(&plan);
        let cancel = cancel.clone();
        let cancel_flag = cancel_flag.clone();
        pool().submit(
            args.priority,
            args.cancel
                .as_ref()
                .map(|path| path.with_extension("foreground")),
            Box::new(move || {
                if Instant::now() < deadline && !is_cancelled(&cancel, &cancel_flag) {
                    source.warm_raster_color(&plan);
                }
                drop(source);
                let _ = done.send(());
            }),
        );
        ready
    });
    if let Some(ready) = color_ready.take() {
        let _ = ready.recv();
    }
    let (sender, receiver) = mpsc::channel::<(usize, usize, Result<Completed, String>)>();
    let mut next = 0;
    let mut imported = 0;
    let mut active = 0;
    let mut free = FreeLanes::new(count);
    let mut pending = VecDeque::new();
    let mut ready = BTreeMap::new();
    let mut import_wait = Duration::ZERO;
    let mut longest_wait = Duration::ZERO;
    let mut reordered = 0;
    let mut stream = stream_enabled
        .then(|| std::fs::File::create(args.output.with_extension("resources")))
        .and_then(Result::ok)
        .map(std::io::BufWriter::new);
    let mut groups = StagedGeometryGroups::default();
    let mut resource_cursor = 0;
    let mut command_cursor = 0;
    let mut seen_paths = std::collections::HashSet::new();
    let mut resource_budget = 32 * MIB;
    let trace_enabled = !args.memory_only && args.trace_lanes.is_some();
    let mut lane_spans: Vec<(i32, &'static str, u64, u64)> = Vec::new();
    let mut active_m_spans: BTreeMap<usize, (u64, u64)> = BTreeMap::new();
    let mut builder = NativeSceneBuilder::new(bounds_workers, args.pack_images);
    let result = (|| {
        while imported < tasks.len() {
            if Instant::now() >= deadline {
                return Err("GPU scene time budget exceeded".into());
            }
            if is_cancelled(&cancel, &cancel_flag) {
                return Err("GPU scene preparation cancelled".into());
            }
            if color_ready
                .as_ref()
                .is_some_and(|ready| !matches!(ready.try_recv(), Err(mpsc::TryRecvError::Empty)))
            {
                color_ready = None;
            }
            let reserved_lane = usize::from(color_ready.is_some());
            while free.len() > reserved_lane {
                // Reserve in PDF order even if execution within the window is
                // reordered. The next result the importer needs always owns
                // its reservation before later tasks can claim theirs.
                let boundary = if prioritize_layers {
                    pending.front().map_or(next, |&(index, _)| index) + count * 2
                } else {
                    next + 1
                };
                while next < tasks.len().min(boundary) {
                    if color_ready.is_some() && tasks[next].raster {
                        break;
                    }
                    let Some(reservation) = pool().try_reserve(tasks[next].bytes) else {
                        break;
                    };
                    pending.push_back((next, reservation));
                    next += 1;
                }
                let position = if prioritize_layers { next_reserved_task(&pending, &tasks, imported) } else { 0 };
                let Some((index, reservation)) = pending.remove(position) else {
                    break;
                };
                reordered += usize::from(position != 0);
                let lane = free.take();
                let task = tasks[index].clone();
                let page = Arc::clone(&page);
                let plan = Arc::clone(&plan);
                let sender = sender.clone();
                let cancel = cancel.clone();
                let cancel_flag = cancel_flag.clone();
                pool().submit(
                    args.priority,
                    args.cancel
                        .as_ref()
                        .map(|path| path.with_extension("foreground")),
                    Box::new(move || {
                        let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                            if Instant::now() >= deadline
                                || is_cancelled(&cancel, &cancel_flag)
                            {
                                return Err("GPU scene preparation cancelled or timed out".into());
                            }
                            let mut slot = page.lanes[lane]
                                .lock()
                                .map_err(|_| "renderer lane poisoned")?;
                            if slot.is_none() {
                                *slot = Some(page.source.as_ref().unwrap().clone_lane()?);
                            }
                            let worker_idx = current_pool_worker().unwrap_or(lane);
                            let t0 = trace_enabled.then(clock::now_ns);
                            let buffer = slot
                                .as_mut()
                                .unwrap()
                                .materialize(&plan[task.start..task.end])?;
                            let timing = t0.map(|start_ns| (worker_idx, start_ns, clock::now_ns()));
                            Ok(Completed {
                                buffer,
                                _reservation: reservation,
                                finished: measure.then(Instant::now),
                                timing,
                            })
                        }))
                        .unwrap_or_else(|_| Err("GPU preparation lane panicked".into()));
                        drop(page);
                        let _ = sender.send((index, lane, result));
                    }),
                );
                active += 1;
            }
            match receiver.recv_timeout(Duration::from_millis(2)) {
                Ok((index, lane, result)) => {
                    active -= 1;
                    free.release(lane);
                    let completed = result?;
                    if let Some((worker_idx, start_ns, end_ns)) = completed.timing {
                        if end_ns > start_ns {
                            if let Some((prev_start, prev_end)) = active_m_spans.get(&worker_idx).copied() {
                                if start_ns.saturating_sub(prev_end) < 2_000_000 {
                                    active_m_spans.insert(
                                        worker_idx,
                                        (prev_start.min(start_ns), prev_end.max(end_ns)),
                                    );
                                } else {
                                    lane_spans.push((worker_idx as i32, "M", prev_start, prev_end));
                                    active_m_spans.insert(worker_idx, (start_ns, end_ns));
                                }
                            } else {
                                active_m_spans.insert(worker_idx, (start_ns, end_ns));
                            }
                        }
                    }
                    ready.insert(index, completed);
                    // Only consecutive completed records can enter the importer.
                    // Import/packing overlaps decoding of the other objects.
                    while let Some(completed) = ready.remove(&imported) {
                        if let Some(finished) = completed.finished {
                            let wait = finished.elapsed();
                            import_wait += wait;
                            longest_wait = longest_wait.max(wait);
                        }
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
        for (worker_idx, (start_ns, end_ns)) in active_m_spans {
            lane_spans.push((worker_idx as i32, "M", start_ns, end_ns));
        }
        if bounds_workers == 1 {
            let t0 = trace_enabled.then(clock::now_ns);
            let finish_res = builder.finish().map_err(|e| e.to_string());
            if let Some(t0) = t0 {
                let t1 = clock::now_ns();
                if t1 > t0 {
                    lane_spans.push((-1, "B", t0, t1));
                }
            }
            return finish_res;
        }
        let bounds_spans = trace_enabled.then(|| Arc::new(Mutex::new(Vec::new())));
        let finish_res = builder
            .finish_scheduled(bounds_workers, |batches| {
                let (sender, receiver) = mpsc::channel();
                let expected = batches.len();
                for (batch_idx, batch) in batches.into_iter().enumerate() {
                    let sender = sender.clone();
                    let bounds_spans = bounds_spans.clone();
                    let lane = batch_idx % bounds_workers.max(1);
                    pool().submit(
                        args.priority,
                        args.cancel.as_ref().map(|p| p.with_extension("foreground")),
                        Box::new(move || {
                            let result =
                                std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                                    let t0 = bounds_spans.is_some().then(clock::now_ns);
                                    let res = batch.run();
                                    if let (Some(t0), Some(spans)) = (t0, &bounds_spans) {
                                        let t1 = clock::now_ns();
                                        if t1 > t0 {
                                            let worker_idx = current_pool_worker().unwrap_or(lane);
                                            if let Ok(mut guard) = spans.lock() {
                                                guard.push((worker_idx as i32, "B", t0, t1));
                                            }
                                        }
                                    }
                                    res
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
            .map_err(|e| e.to_string());
        if let Some(spans) = bounds_spans {
            if let Ok(guard) = spans.lock() {
                lane_spans.extend(guard.iter().copied());
            }
        }
        finish_res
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
    if result.is_ok() && !args.memory_only {
        if let Some(path) = &args.trace_lanes {
            if !lane_spans.is_empty() {
                use std::fmt::Write as _;
                let mut text = String::new();
                for (lane, kind, start_ns, end_ns) in &lane_spans {
                    let _ = writeln!(text, "{lane}\t{kind}\t{start_ns}\t{end_ns}");
                }
                let temporary = path.with_extension("lanes.tmp");
                if std::fs::write(&temporary, text).is_ok() {
                    let _ = std::fs::rename(temporary, path);
                }
            }
        }
    }
    if measure {
        eprintln!("leaflet-prep lanes={count} bounds_lanes={bounds_workers} requests={} raster_requests={} estimated_bytes={} tasks={} reordered={reordered} import_wait_ms={:.3} max_wait_ms={:.3} prep_ms={:.3}",
                  estimate.requests, estimate.raster_requests, estimate.raster_work, tasks.len(), import_wait.as_secs_f64() * 1000., longest_wait.as_secs_f64() * 1000.,
                  prep_start.elapsed().as_secs_f64() * 1000.);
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
        assert!(estimate_scene(&plan, &metadata).direct);

        metadata[..4].copy_from_slice(&13u32.to_le_bytes());
        assert!(!estimate_scene(&plan, &metadata).direct);
        metadata[..4].copy_from_slice(&9u32.to_le_bytes());
        plan[..4].copy_from_slice(&5u32.to_le_bytes());
        metadata[4..8].copy_from_slice(&(800u32 | 600 << 16).to_le_bytes());
        assert!(estimate_scene(&plan, &metadata).direct);
        metadata[4..8].copy_from_slice(&(2_000u32 | 2_000 << 16).to_le_bytes());
        assert!(!estimate_scene(&plan, &metadata).direct);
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
    fn estimated_work_stays_within_the_machine_and_job_limits() {
        let estimate = SceneEstimate {
            direct: false, requests: 9000, raster_requests: 32, raster_work: 64 * MIB,
        };
        assert_eq!(estimate.materialization_workers(1), 1);
        assert_eq!(estimate.materialization_workers(4), 4);
        assert_eq!(estimate.materialization_workers(8), 8);
        assert_eq!(estimate.bounds_workers(8), 4);
    }

    #[test]
    fn idle_lanes_rotate_in_completion_order() {
        let mut free = FreeLanes::new(4);
        assert_eq!([free.take(), free.take(), free.take()], [0, 1, 2]);
        free.release(2);
        free.release(0);
        free.release(1);
        assert_eq!([free.take(), free.take(), free.take(), free.take()], [3, 2, 0, 1]);
    }

    #[test]
    fn viewport_lanes_scale_without_changing_full_page_policy() {
        let mut e = SceneEstimate { direct: false, requests: 8, raster_requests: 8, raster_work: 0 };
        for (mib, lanes) in [(1,1), (2,2), (5,3), (7,4), (64,4)] {
            e.raster_work = mib * MIB;
            assert_eq!(e.lanes_for(8, true), lanes);
            assert_eq!(e.lanes_for(1, true), 1);
        }
        e.raster_work = 5 * MIB;
        assert_eq!(e.lanes_for(8, false), 1);
        e.raster_requests = 1;
        assert_eq!(e.lanes_for(8, true), 1);
    }

    #[test]
    fn viewport_parallelism_requires_multiple_expensive_requests() {
        let mut metadata = [0u8; 2 * 48];
        let mut plan = [0u8; 2 * REQUEST];
        plan[REQUEST + 4..REQUEST + 8].copy_from_slice(&1u32.to_le_bytes());
        assert_eq!(estimate_scene(&plan, &metadata).materialization_workers(8), 1);
        for record in metadata.chunks_exact_mut(48) {
            record[..4].copy_from_slice(&9u32.to_le_bytes());
            record[4..8].copy_from_slice(&(1024u32 | 1024 << 16).to_le_bytes());
        }
        assert_eq!(estimate_scene(&plan[..REQUEST], &metadata).materialization_workers(8), 1);
        let estimate = estimate_scene(&plan, &metadata);
        assert_eq!(estimate.materialization_workers(8), 2);
        assert_eq!(estimate.bounds_workers(8), 1);
    }

    #[test]
    fn pool_rotates_idle_workers_and_reports_thread_index() {
        let shared = Pool::new(4, 16);
        let (tx, rx) = mpsc::channel();
        let mut seen = Vec::new();
        for _ in 0..5 {
            let tx = tx.clone();
            shared.submit(0, None, Box::new(move || {
                tx.send(current_pool_worker()).unwrap();
            }));
            seen.push(rx.recv_timeout(Duration::from_secs(2)).unwrap());
            let deadline = Instant::now() + Duration::from_secs(2);
            while shared.state.lock().unwrap().worker_busy.iter().any(|&b| b) {
                assert!(Instant::now() < deadline, "pool worker stayed busy");
                std::thread::yield_now();
            }
        }
        assert_eq!(seen, vec![Some(0), Some(1), Some(2), Some(3), Some(0)]);
    }

    #[test]
    fn layer_order_respects_the_next_import_and_prioritizes_only_heavy_work() {
        let tasks = [60, 300, 90, 1200].map(|cost| Task {
            start: 0, end: 0, bytes: MIB, cost, raster: false,
        });
        let mut pending = VecDeque::from([(1, ()), (2, ()), (3, ())]);
        assert_eq!(next_reserved_task(&pending, &tasks, 1), 0);
        assert_eq!(next_reserved_task(&pending, &tasks, 0), 2);
        pending.pop_back();
        assert_eq!(next_reserved_task(&pending, &tasks, 0), 0);
    }
}
