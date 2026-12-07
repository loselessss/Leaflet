"""Idle, cancellable preparation of nearby pages using the scene worker."""

import logging
import os
import time

from .settings import render_worker_limit
from .render_memory import render_memory, vector_gpu_budget, MIB
from .zoom_limits import MAX_PREFETCH_RASTER_SCALE

try:
    from ._path_packer import (
        ReaderPrefetchWindow, reader_prefetch_excess_workers, reader_prefetch_worker_room,
    )
except ImportError:
    ReaderPrefetchWindow = None

_log = logging.getLogger(__name__)
PREFETCH_WORKER_RESERVE = 128 * MIB


class ReaderPrefetchMixin:
    def _init_prefetch_state(self):
        self._prefetch_direction = 1
        self._prefetch_anchor = None
        self._prefetch_ready = {}
        self._prefetch_failures = {}
        self._prefetch_jobs = {}
        self._prefetch_window_key = None
        self._prefetch_window = None
        self._prefetch_candidates = []
        self._page_switch_started = None
        self._prefetch_metrics = {
            "scene_prepare_ms": 0.0, "prefetch_hit": 0,
            "page_switch_to_first_frame_ms": 0.0, "cancelled_jobs": 0,
        }

    def prefetch_diagnostic(self):
        packed = getattr(self._document, '_gpu_packed_cache', None)
        return dict(self._prefetch_metrics, cache_bytes=(
            self._document._gpu_vector_cache_bytes if self._document else 0),
            packed_pages=len(packed.entries) if packed else 0,
            packed_bytes=packed.bytes if packed else 0,
            packed_hits=packed.hits if packed else 0,
            active_workers=len(self._prefetch_jobs),
            worker_reserved_bytes=self._prefetch_worker_bytes())

    def _prefetch_worker_bytes(self):
        return sum(job.get("reservation", PREFETCH_WORKER_RESERVE)
                   for job in self._prefetch_jobs.values())

    def _prefetch_worker_room(self):
        memory = render_memory()
        return bool(ReaderPrefetchWindow is not None and memory.prefetch_pages and
                    reader_prefetch_worker_room(
                        [job.get('reservation', PREFETCH_WORKER_RESERVE)
                         for job in self._prefetch_jobs.values()],
                        memory.scene_bytes, render_worker_limit()))

    def _stop_prefetch_workers(self):
        for page in tuple(self._prefetch_jobs):
            self._cancel_prefetch_worker(page)

    def _cancel_prefetch_worker(self, page):
        job = self._prefetch_jobs.pop(page, None)
        if job is not None:
            self._prefetch_metrics["cancelled_jobs"] += 1
            self._prefetch_attempted.discard((job["generation"], job["page"], job["scale"]))
            self._dispose_vector_refine_job(job["process"], job)

    def _trim_prefetch_workers(self):
        from .render_memory import process_memory_bytes
        nearby = self._nearby_prefetch_window()
        enabled = self._document is not None and self._prefetch_enabled() and self.isVisible()
        reservations = []
        for page, job in tuple(self._prefetch_jobs.items()):
            if (nearby is None or not enabled or job["document"] is not self._document or
                    job["generation"] != self._document.render_generation or page not in nearby):
                self._cancel_prefetch_worker(page)
                continue
            job["reservation"] = max(job["reservation"],
                process_memory_bytes(job["process"]) + 32 * MIB)
            reservations.append((page, job["reservation"]))
        # The worker allowance is separate from the bounded hot/packed cache.
        # Together these use at most twice the adaptive scene budget.
        if reservations:
            for page in reader_prefetch_excess_workers(reservations, render_memory().scene_bytes):
                self._cancel_prefetch_worker(page)

    def _prefetch_enabled(self):
        return ReaderPrefetchWindow is not None and os.environ.get("LEAFLET_SCENE_PREFETCH", "1").lower() not in (
            "0", "false", "off", "no")

    def _begin_page_switch(self, document, active_page):
        changed = document is not self._document
        if changed:
            self._prefetch_direction = 1
            self._prefetch_ready.clear()
            self._prefetch_failures.clear()
        elif self._prefetch_anchor is not None and active_page != self._prefetch_anchor:
            self._prefetch_direction = 1 if active_page > self._prefetch_anchor else -1
        self._prefetch_anchor = active_page
        self._page_switch_started = time.perf_counter()

    def _record_first_page_frame(self):
        if self._page_switch_started is not None:
            self._prefetch_metrics["page_switch_to_first_frame_ms"] = (
                time.perf_counter() - self._page_switch_started) * 1000
            self._page_switch_started = None
            _log.debug("reader prefetch %s", self.prefetch_diagnostic())

    def _trim_nearby_native_pages(self):
        from .core import _gpu_scene_upload_cost
        video = None
        surface = self._d2d_surface
        if surface is not None and getattr(type(surface), 'supports_video_memory_query', False):
            video = surface.video_memory()
        budget = vector_gpu_budget(self._document.gpu_scene_memory_budget(), video)
        self._native_retention_budget = budget
        used = 0
        if self._gpu_overview_page is not None and self._gpu_overview_page not in self._page_sizes:
            self._release_gpu_overview()
        if self._standby_gpu_scene is not None:
            page, cached = self._standby_gpu_scene
            cost = _gpu_scene_upload_cost(cached[0])
            if page not in self._page_sizes or cost > budget:
                self._release_standby_gpu_scene(archive=True)
            else:
                used = cost
        for page in reversed(tuple(self._d2d_vector_paths)):
            cached = self._d2d_vector_paths[page]
            if page in self._page_sizes:
                continue
            cost = _gpu_scene_upload_cost(cached[0])
            current = (self._vector_viewport_pages.get(page)
                       if getattr(self, '_document_generation', None) == self._document.render_generation else None)
            if current is not cached[0]:
                current = self._document.cached_gpu_vector_page(
                    page, cached[0].raster_scale, memory_only=True, restore_compressed=False)
            if self._document.has_packed_gpu_scene(page, cached[0].raster_scale):
                current = None  # Release the raw packet reference held by inactive native scenes too.
            if current is not cached[0] or used + cost > budget:
                self._discard_native_vector_page(page)
            else:
                used += cost
        for page, scene in tuple(self._vector_viewport_pages.items()):
            if page not in self._page_sizes and page not in self._d2d_vector_paths:
                self._document.stash_gpu_viewport_scene(page, scene)
                del self._vector_viewport_pages[page]

    def _nearby_prefetch_window(self):
        document = self._document
        if ReaderPrefetchWindow is None or document is None or not self._page_sizes:
            return None
        memory = render_memory()
        key = (tuple(self._page_sizes), document.page_count, self._prefetch_direction > 0,
               memory.prefetch_pages, memory.scene_bytes, document.gpu_scene_memory_budget(),
               document._gpu_vector_cache_bytes, len(document._gpu_vector_cache))
        if key != self._prefetch_window_key:
            self._prefetch_window = ReaderPrefetchWindow(*key)
            self._prefetch_window_key = key
            self._prefetch_candidates = None
        return self._prefetch_window

    def _nearby_prefetch_pages(self):
        window = self._nearby_prefetch_window()
        if window is None:
            return []
        if self._prefetch_candidates is None:
            self._prefetch_candidates = window.pages()
        return self._prefetch_candidates

    def _schedule_page_prefetch(self, delay=180):
        self._prefetch_timer.stop()
        if (self._prefetch_enabled() and self._document is not None and
                self._d2d_requested and self.isVisible()):
            self._prefetch_timer.start(delay)

    def _pause_page_prefetch(self):
        # Scrolling alone does not invalidate preparation of the next page.
        # Navigation and memory pressure can still cancel outdated work.
        self._schedule_page_prefetch()

    def _prefetch_next_page(self):
        document = self._document
        if (not self._prefetch_enabled() or document is None or
                not self.isVisible() or not self._d2d_requested):
            return
        if self._gpu_pan_idle_timer.isActive() or self._zoom_animation_timer.isActive():
            self._schedule_page_prefetch()
            return
        self._trim_prefetch_workers()
        if ((self._vector_refine_pages and self._vector_refine_process is None) or
                getattr(self, "_gpu_initial_frame_pending", False)):
            self._schedule_page_prefetch()
            return
        document.reserve_gpu_scene_memory(32 * MIB, self._page_sizes)
        document.trim_gpu_scene_memory(self._page_sizes)
        self._trim_nearby_native_pages()
        budget = document.gpu_scene_memory_budget()
        if budget - document._gpu_vector_cache_bytes < 32 * MIB:
            return
        # Keep nearby pages at base density. Their images can be refined for
        # the visible viewport when the user actually turns to them.
        scale = min(self._vector_raster_scale(), MAX_PREFETCH_RASTER_SCALE)
        generation = document.render_generation
        nearby = self._nearby_prefetch_window()
        if nearby is None:
            return
        self._prefetch_ready = {page: value for page, value in self._prefetch_ready.items()
                                if page in nearby and value[0] == generation}
        self._prefetch_failures = {page: value for page, value in self._prefetch_failures.items()
                                   if page in nearby and value[0] == generation and value[1] == scale}
        self._prefetch_attempted = {key for key in self._prefetch_attempted
                                   if key[0] == generation and key[1] in nearby and key[2] == scale}
        for page in self._nearby_prefetch_pages():
            key = generation, page, scale
            if document.has_packed_gpu_scene(page, scale):
                continue  # Leave the RAM archive packed until the reader actually needs it.
            prepared = document.cached_gpu_vector_page(page, scale, memory_only=True,
                                                       restore_compressed=False)
            if prepared is not None:
                # Upload one page per idle turn, including complex posters.
                # Actual RAM/VRAM budgets replace command-count/page-count caps.
                from .core import _gpu_scene_upload_cost
                resident = sum(_gpu_scene_upload_cost(cached[0]) for p, cached in self._d2d_vector_paths.items()
                               if p not in self._page_sizes)
                if (self._vector_refine_process is None and self._d2d_surface is not None and prepared.compiled_packet and
                        resident + _gpu_scene_upload_cost(prepared) <= self._native_retention_budget and
                        page not in self._d2d_vector_paths):
                    try:
                        self._native_vector_draws(page, prepared)
                        self._trim_nearby_native_pages()
                    except (OSError, RuntimeError, ValueError):
                        self._discard_native_vector_page(page)
                    else:
                        self._schedule_page_prefetch()
                        return
                continue
            if page in self._prefetch_jobs or key in self._prefetch_attempted or page in self._prefetch_failures:
                continue
            if not self._prefetch_worker_room():
                return
            self._prefetch_attempted.add(key)
            self._start_vector_refine_worker(page, speculative=True, scale=scale)
            return
