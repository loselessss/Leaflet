use pyo3::prelude::*;
use std::sync::OnceLock;

const MIB: usize = 1024 * 1024;
const WORKER_RESERVE: usize = 128 * MIB;

#[pyclass(frozen, module = "pdfeditor._path_packer")]
pub struct ReaderPrefetchWindow {
    first: usize,
    last: usize,
    left: usize,
    right: usize,
    count: usize,
    forward: bool,
}

#[pymethods]
impl ReaderPrefetchWindow {
    #[new]
    pub fn new(
        visible: Vec<usize>, page_count: usize, forward: bool, memory_pages: usize,
        scene_bytes: usize, document_bytes: usize, cached_bytes: usize, cached_pages: usize,
    ) -> Self {
        let first = visible.iter().copied().min().unwrap_or(0);
        let last = visible.iter().copied().max().unwrap_or(0);
        let left = first.min(page_count);
        let right = page_count.saturating_sub(last.saturating_add(1));
        let mut count = memory_pages;
        if cached_pages != 0 {
            let average = (cached_bytes / cached_pages).max(MIB);
            let budget = (scene_bytes.saturating_mul(3) / 4).min(document_bytes);
            count = count.max(budget / average);
        }
        if memory_pages == 0 || visible.is_empty() {
            count = 0;
        }
        let count = count.min(left + right);
        Self { first, last, left, right, count, forward }
    }

    pub fn pages(&self) -> Vec<usize> {
        let mut pages = Vec::with_capacity(self.count);
        for distance in 1..=self.count.min(self.left.max(self.right)) {
            let left = (distance <= self.left).then(|| self.first - distance);
            let right = (distance <= self.right).then(|| self.last + distance);
            let pair = if self.forward { [right, left] } else { [left, right] };
            for page in pair.into_iter().flatten() {
                pages.push(page);
                if pages.len() == self.count {
                    return pages;
                }
            }
        }
        pages
    }

    pub fn __contains__(&self, page: usize) -> bool {
        let (distance, same, opposite, preferred) = if page < self.first {
            (self.first - page, self.left, self.right, !self.forward)
        } else if page > self.last {
            (page - self.last, self.right, self.left, self.forward)
        } else {
            return false;
        };
        let opposite_before = if preferred { distance - 1 } else { distance };
        distance <= same && distance.saturating_add(opposite.min(opposite_before)) <= self.count
    }
}

#[pyfunction]
#[pyo3(signature = (reservations, budget, worker_limit=None))]
pub fn reader_prefetch_worker_room(
    reservations: Vec<usize>, budget: usize, worker_limit: Option<usize>,
) -> bool {
    static DEFAULT_LIMIT: OnceLock<usize> = OnceLock::new();
    let limit = worker_limit.unwrap_or_else(|| *DEFAULT_LIMIT.get_or_init(|| {
        std::thread::available_parallelism().map_or(1, |count| count.get()) / 2
    })).clamp(1, 4);
    let occupied = reservations.iter().fold(WORKER_RESERVE, |sum, bytes| sum.saturating_add(*bytes));
    reservations.len() < limit && occupied <= budget
}

#[pyfunction]
pub fn reader_prefetch_excess_workers(jobs: Vec<(usize, usize)>, budget: usize) -> Vec<usize> {
    let mut occupied = jobs.iter().fold(0usize, |sum, (_, bytes)| sum.saturating_add(*bytes));
    let mut cancelled = Vec::new();
    for (page, bytes) in jobs.into_iter().rev() {
        if occupied <= budget {
            break;
        }
        cancelled.push(page);
        occupied -= bytes;
    }
    cancelled
}
