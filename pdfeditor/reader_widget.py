"""PyQt widget and compatibility signatures for the Rust PDF reader."""

import os
import shutil
import subprocess
import time

from PyQt5.QtCore import QPointF, QRectF, Qt, QTimer, pyqtSignal
from PyQt5.QtGui import (QImage, QMouseEvent, QPainter, QPixmap,
                         QTransform)
from PyQt5.QtWidgets import QGraphicsView, QOpenGLWidget, QWidget

from . import _path_packer as _rust, settings
from .frame_delivery import FrameDelivery
from .ui_orchestrator import Lane, orchestrator
from ._path_packer import (
    READER_MAX_VISIBLE_TILES as MAX_VISIBLE_TILES,
    READER_TILE_PIXELS as TILE_PIXELS,
    ReaderLayout, reader_accept_raster_result, reader_animate_zoom, reader_apply_preview_zoom,
    reader_clear_document, reader_context_menu,
    reader_cpu_tiles_needed, reader_discard_initial_previews, reader_draw_background,
    reader_draw_vector_page,
    reader_draw_gpu_overlays, reader_draw_gpu_tiles,
    reader_focus_out, reader_hide, reader_key_event, reader_leave, reader_mouse_event,
    reader_layout_pages, reader_paint_gpu, reader_paint_event, reader_preview_zoom,
    reader_refresh_density, reader_refresh_next_vector_page, reader_rotate_page,
    reader_page_preview, reader_plan_tiles, reader_poll_initial_previews,
    reader_poll_vector_job, reader_poll_vector_worker,
    reader_render_document, reader_render_next_tile, reader_schedule_initial_preview,
    reader_schedule_vector_refine,
    reader_show, reader_start_zoom_animation, reader_stop_rendering, reader_stop_vector_worker,
    reader_store_raster_tile,
    reader_upload_vector_scene,
    reader_vector_scale, reader_visible_fraction,
    reader_wheel_event,
)
from .theme import reader_background
try:
    from ._path_packer import (
        GpuScene,
        GpuSurface,
        probe_gpu_backend as _rust_probe_gpu_backend,
    )
except ImportError:
    GpuScene = GpuSurface = _rust_probe_gpu_backend = None


def probe_d2d_backend(path=None):
    if _rust_probe_gpu_backend is not None:
        info = _rust_probe_gpu_backend(path)
        # Set before the scene worker starts. Keep explicit QA overrides local
        # to their launch, and keep the D2D-only path on its native ICC effect.
        if path is None and getattr(info, "is_dx12", False):
            os.environ.setdefault("LEAFLET_DX12_COLOR_IMPORT", "1")
            os.environ.setdefault("LEAFLET_CMYK_PAGE", "1")
        return info
    from .d2d_backend import probe_d2d_backend as _legacy_probe
    return _legacy_probe(path)


def _gpu_surface_class():
    if GpuSurface is not None:
        return GpuSurface
    from .d2d_backend import D2DSurface
    return D2DSurface


def _gpu_scene_class():
    if GpuScene is not None:
        return GpuScene
    from .d2d_backend import D2DScene
    return D2DScene


D2DSurface = GpuSurface
D2DScene = GpuScene
from .wheel_pan import pan_wheel_event, wheel_scroll_delta
from .zoom_limits import ZoomLimits, MAX_RASTER_SCALE
from .widgets import (EDIT_BOX_COLOR, SEARCH_COLOR, SEARCH_CUR_COLOR, SEL_COLOR,
                      PageCanvas, qimage_from_render)

TILE_CACHE_BYTES = 64 * 1024 * 1024
PREVIEW_PIXELS = 1_000_000
INITIAL_GPU_PREVIEW_PIXELS = 1_000_000
GPU_PREVIEW_PROBE_WAIT_SECONDS = 0.15
GPU_PREVIEW_DIRECT_WAIT_SECONDS = 0.75
GPU_EXPENSIVE_FIRST_FRAME_FEATURES = frozenset(
    ("gpu-mask", "gpu-backdrop", "rgb-transparency-approximation", "cpu-island"))
GPU_FALLBACK_PREVIEW_PIXELS = 400_000
GPU_SCENE_TIMEOUT_SECONDS = 1.0
FORCED_GPU_SCENE_TIMEOUT_SECONDS = 10.0
DEFERRED_GPU_SCENE_TIMEOUT_SECONDS = 10.0
GPU_SCENE_WORKER_TIMEOUT_SECONDS = 12.0
VECTOR_SCENE_REFINE_DELAY_MS = 120
ZOOM_ANIMATION_DURATION_SECONDS = 0.12
ZOOM_ANIMATION_FRAME_MS = 16
ZOOM_DIRECT_MAX_COMMANDS = 512
ZOOM_DIRECT_MAX_PACKET_BYTES = 512 * 1024
ZOOM_ADAPTIVE_MAX_COMMANDS = 4096
ZOOM_ADAPTIVE_MAX_PACKET_BYTES = 4 * 1024 * 1024
ZOOM_ADAPTIVE_FAST_SECONDS = 0.010
ZOOM_ADAPTIVE_SLOW_SECONDS = ZOOM_ANIMATION_FRAME_MS / 1000
GPU_PAN_IDLE_MS = 16
CPU_RASTER_SCENE_FEATURES = frozenset(("raster-shading", "cpu-island", "raster-pattern", "text-raster-fallback"))
GPU_PENDING_SCENE_REASONS = frozenset(("GPU scene awaiting first frame",
    "GPU scene deferred by complexity probe", "GPU scene time budget exceeded"))
_CURRENT_ZOOM_ANCHOR = object()
_CPU_PREVIEW_FRAME = object()
_WAITING_GPU_FRAME = object()


def _rect_values(rect):
    return rect.x(), rect.y(), rect.width(), rect.height()


def _raster_pixmap(width, height, stride, samples):
    return QPixmap.fromImage(qimage_from_render(width, height, stride, samples))


def _axis_aligned_clip_rect(item):
    """Return a simple local rectangle that stays axis-aligned on the page."""
    return _rust.reader_axis_aligned_clip_rect(item)


def opengl_allowed(render_mode=None):
    return _rust.reader_opengl_allowed(render_mode, settings)


class _ReaderCanvas(PageCanvas):
    """Reuse selection/link interaction state, not a page-sized native surface."""

    def __init__(self, owner):
        self.owner = owner
        super().__init__(owner)
        self.hide()

    def update(self, *args):
        self.owner.viewport().update()

    def setCursor(self, cursor):
        super().setCursor(cursor)
        self.owner.viewport().setCursor(cursor)

    def _page_point(self, pos):
        hit = self.owner._reader_layout.page_point((pos.x(), pos.y()))
        return None if hit is None else (hit[0], QPointF(*hit[1]))


class ReaderPageView(ZoomLimits, QGraphicsView):
    zoom_changed = pyqtSignal(float)
    page_flip = pyqtSignal(int)
    viewport_changed = pyqtSignal()
    render_failed = pyqtSignal(str)
    render_device_changed = pyqtSignal(str)
    render_preparation_changed = pyqtSignal(bool)
    ZOOM_MIN = 0.1
    FLIP_THRESHOLD = 120

    def __init__(self, parent=None, *, use_opengl=None, document_colors=False):
        super().__init__(parent)
        self._ui_dispatch = orchestrator()
        self._frames = FrameDelivery(self)
        self._adaptive_lod = os.environ.get("LEAFLET_ADAPTIVE_LOD") == "1"
        self._lod_fast_motion = False
        _rust.reader_initialize_widget(self, _ReaderCanvas, use_opengl, document_colors,
                                       opengl_allowed, 55 if self._adaptive_lod else GPU_PAN_IDLE_MS)

    def _update_viewport_widget(self):
        self._ui_dispatch.post(self._present_viewport, Lane.DISPLAY)

    def _present_viewport(self):
        self.viewport().update()
        if self._adaptive_lod and self._d2d_surface is not None:
            self._schedule_visible_sharp_refine()

    def bind_appearance_controller(self, controller):
        _rust.reader_bind_appearance(self, controller)

    def _document_colors_changed(self):
        _rust.reader_document_colors_changed(self, settings)

    def _release_night_masks(self):
        _rust.reader_release_bitmaps(self._night_gpu_masks)

    def _night_plan(self, page, preview):
        return _rust.reader_night_plan(self, page, preview)

    def _configure_render_backend(self, render_mode, enable_opengl):
        _rust.reader_configure_backend(self, render_mode, enable_opengl, probe_d2d_backend,
                                      QWidget, QOpenGLWidget, Qt)

    def apply_cpu_display_color(self):
        _rust.reader_apply_cpu_color(self, settings)

    def set_render_backend(self, mode):
        """Replace the display surface without reopening or modifying the PDF."""
        if self._document is not None:
            self._document.__dict__.pop("_gpu_faults", None)
            self._document.__dict__.pop("_gpu_cpu_reason", None)
        self._gpu_restore = None
        _rust.reader_set_render_backend(self, mode, settings.RENDER_BACKENDS, opengl_allowed)

    @property
    def composition_backend(self):
        return _rust.reader_display_device(self, True)

    @property
    def render_device(self):
        return _rust.reader_display_device(self, False)

    def render_diagnostic(self, page):
        """Return the actual per-page display path for optional UI diagnostics."""
        return _rust.reader_render_diagnostic(self, page, GPU_PENDING_SCENE_REASONS, CPU_RASTER_SCENE_FEATURES)

    def _vector_raster_scale(self, zoom=None):
        return _rust.reader_viewport_raster_scale(self, zoom, MAX_RASTER_SCALE)

    def _gpu_vector_page(self, document, page):
        return _rust.reader_get_vector_page(self, document, page)

    def _gpu_scene_timeout_seconds(self):
        return _rust.reader_zoom_scene_timeout(self, FORCED_GPU_SCENE_TIMEOUT_SECONDS, GPU_SCENE_TIMEOUT_SECONDS)

    def _refresh_vector_page_for_zoom(self, page):
        return _rust.reader_refresh_vector_page(self, page)

    def _gpu_visible_region(self, page, padded=False, guard=False):
        return _rust.reader_gpu_visible_region(self, page, padded, guard)

    def _viewport_scene_covers(self, page, scene, guard=False):
        return _rust.reader_viewport_scene_covers(self, page, scene, guard)

    def _display_vector_scene(self, page):
        return _rust.reader_display_scene(self, page)

    def _image_refinement_pending(self, page, scene):
        return _rust.reader_image_refinement_pending(self, page, scene)

    def _schedule_vector_refine(self, delay=VECTOR_SCENE_REFINE_DELAY_MS, *, guard=True):
        reader_schedule_vector_refine(self, delay, guard, GPU_PENDING_SCENE_REASONS)

    def _refresh_next_vector_page(self):
        reader_refresh_next_vector_page(self, GPU_PENDING_SCENE_REASONS)

    def _start_vector_refine_worker(self, page, *, speculative=False, scale=None):
        from .native_scene_service import scene_launch
        with scene_launch():
            _rust.reader_start_vector_worker(self, page, speculative, scale, settings,
                                             DEFERRED_GPU_SCENE_TIMEOUT_SECONDS, GPU_SCENE_WORKER_TIMEOUT_SECONDS)

    def _poll_vector_refine_worker(self):
        reader_poll_vector_worker(self)

    def _install_viewport_scene(self, page, scene, *, native=None):
        from .core import _gpu_scene_upload_cost

        _rust.reader_install_viewport_scene(self, page, scene, native, _gpu_scene_upload_cost)

    def _draw_standby_gpu_scene(self, page):
        return _rust.reader_draw_standby_scene(self, page)

    def _poll_vector_refine_job(self, process, job):
        from .core import _gpu_scene_cost
        from .gpu_raster import VectorPage
        from .render_memory import render_memory
        from .scene_worker_result import SceneResultRead

        reader_poll_vector_job(self, process, job, time.monotonic, time.perf_counter,
                               render_memory, SceneResultRead, VectorPage, _gpu_scene_cost, shutil.rmtree)

    def _finish_failed_vector_refine(self, page, reason=None):
        # Keep a usable lower-resolution scene when image refinement fails.
        _rust.reader_finish_failed_refine(self, page, reason, GPU_PENDING_SCENE_REASONS)
        if reason and reason.startswith(("GPU scene worker exited", "GPU scene worker timed out",
                                         "GPU scene worker could not start", "GPU scene worker returned")):
            self._gpu_job_failed(reason)

    def _gpu_job_failed(self, reason):
        """Called on failed jobs only. Never switch viewports inside a paint callback."""
        doc = self._document
        if doc is None or not self._d2d_requested:
            return
        now = time.monotonic()
        recent = [t for t in getattr(doc, "_gpu_faults", ()) if now - t < 30.]
        doc._gpu_faults = (recent + [now])[-3:]
        self._backend_failure = str(reason)[:512]
        fatal = any(code in str(reason).lower() for code in (
            "0x887a0005", "0x887a0006", "0x887a0007", "0x887a0020",
            "0x8007000e", "0x80070057"))
        if fatal or len(doc._gpu_faults) >= 3:
            doc._gpu_cpu_reason = self._backend_failure
            QTimer.singleShot(0, self._recover_gpu_document)
        else:
            self._schedule_refine()
            self.viewport().update()

    def _recover_gpu_document(self):
        reason = getattr(self._document, "_gpu_cpu_reason", None)
        if not reason or not self._d2d_requested:
            return
        self._stop_vector_refine_worker()
        self._backend_failure = reason
        self._release_d2d_surface(disable=True)
        self.viewport().update()

    def _stop_vector_refine_worker(self):
        reader_stop_vector_worker(self)

    def _dispose_vector_refine_job(self, process, job):
        _rust.reader_dispose_vector_job(process, job)

    def rasterization_device(self, page):
        """Last completed page frame, not the device used to composite tiles.

        Decoding embedded images is not PDF rasterization. Only raster shading
        and CPU composition islands require CPU page-content rasterization.
        """
        return _rust.reader_rasterization_device(self, page)

    def _notify_render_device(self):
        _rust.reader_notify_device(self)

    def _ensure_gpu(self):
        _rust.reader_ensure_gpu(self, D2DSurface or _gpu_surface_class())

    def _release_d2d_surface(self, *, disable=False):
        self._frames.reset()
        if disable and self._document is not None and self._d2d_requested:
            self._gpu_restore = self._render_mode
            self._document._gpu_cpu_reason = self._backend_failure or "GPU rendering failed"
            self._d2d_hardware_requested = False
        _rust.reader_release_d2d(self, disable)
        if disable and self._document is not None:
            # The swap-chain HWND cannot be reused as the Qt backing store.
            # A failed paint must return before replacing its viewport.
            QTimer.singleShot(0, self._install_cpu_viewport)

    def _install_cpu_viewport(self):
        doc = self._document
        reason = getattr(doc, "_gpu_cpu_reason", None)
        if not reason or self._d2d_requested or self._render_mode == "cpu":
            return
        # Rebuild the visible tiles and preserve the view centre. The public
        # setter clears the document's fault history and the restore policy.
        _rust.reader_set_render_backend(self, "cpu", settings.RENDER_BACKENDS, opengl_allowed)
        self._backend_failure = reason
        self._schedule_refine()
        self.viewport().update()

    def _discard_native_vector_page(self, page, *, preserve_overview=False):
        _rust.reader_discard_native_page(self, page, preserve_overview)

    def _retain_gpu_overview(self, page, cached):
        return _rust.reader_retain_overview(self, page, cached)

    @staticmethod
    def _close_native_vector_scene(cached):
        _rust.reader_close_native_scene(cached)

    def _release_standby_gpu_scene(self, *, archive=False):
        _rust.reader_release_standby(self, archive)

    def _release_gpu_overview(self):
        _rust.reader_release_overview(self)

    def _clear_native_vector_scenes(self, *, archive_standby=False):
        _rust.reader_clear_native_scenes(self, archive_standby)

    @staticmethod
    def _bitmap_bytes(pixmap):
        return _rust.reader_bitmap_bytes(pixmap, QImage.Format_ARGB32_Premultiplied)

    def _native_bitmap(self, cache, key, pixmap):
        return _rust.reader_native_bitmap(self, cache, key, pixmap)

    def _set_page_transform(self, transform):
        _rust.reader_set_draw_transform(self, transform, None, QPointF)

    def _set_item_transform(self, page_transform, item_transform):
        _rust.reader_set_item_transform(self, page_transform, item_transform, QPointF)

    def _native_vector_draws(self, page, scene, *, gpu_stage=None):
        return reader_upload_vector_scene(self, page, scene, gpu_stage, D2DScene or _gpu_scene_class(),
                                          _axis_aligned_clip_rect)

    def _retained_page_transform(self, page):
        return _rust.reader_retained_page_transform(self, page, QPointF)

    def _native_page_transform(self, matrix, origin):
        return _rust.reader_native_page_transform(self, matrix, origin)

    def apply_render_cache_settings(self):
        _rust.reader_apply_cache_settings(self)

    def set_gpu_cpu_preview(self, enabled):
        _rust.reader_set_gpu_preview(self, enabled)

    def _allow_initial_cpu_preview(self, page):
        return _rust.reader_allow_cpu_preview(self, page)

    def _draw_initial_page_without_preview(self, page):
        self._frames.hold_if_waiting(page)
        _rust.reader_first_page_background(self, page)
        return _WAITING_GPU_FRAME

    def _zoom_vector_limits(self, scene):
        return _rust.reader_zoom_vector_limits(self, scene,
                                              (ZOOM_DIRECT_MAX_COMMANDS, ZOOM_DIRECT_MAX_PACKET_BYTES),
                                              (ZOOM_ADAPTIVE_MAX_COMMANDS, ZOOM_ADAPTIVE_MAX_PACKET_BYTES))

    def _has_zoom_vector_headroom(self, retained, requested_zoom):
        return _rust.reader_zoom_headroom(self, retained, requested_zoom)

    def _record_zoom_vector_frame(self, retained_scenes, seconds):
        _rust.reader_record_zoom_frame(self, retained_scenes, seconds,
                                       ZOOM_ADAPTIVE_SLOW_SECONDS, ZOOM_ADAPTIVE_FAST_SECONDS)

    def _draw_vector_page(self, page, scene):
        return reader_draw_vector_page(self, page, scene, _WAITING_GPU_FRAME)

    def _draw_gpu_overlays(self):
        reader_draw_gpu_overlays(self, SEARCH_COLOR, SEL_COLOR, SEARCH_CUR_COLOR, EDIT_BOX_COLOR)

    def _draw_cached_gpu_preview(self, page):
        return _rust.reader_cached_gpu_preview(self, page)

    def _page_preview(self, page):
        return reader_page_preview(self, page, QPixmap, PREVIEW_PIXELS, GPU_FALLBACK_PREVIEW_PIXELS)

    def _schedule_initial_preview(self, page):
        reader_schedule_initial_preview(self, page, time.monotonic)

    def _initial_preview_route(self, page):
        return _rust.reader_initial_preview_route(self, page)

    def _queue_initial_preview(self, page):
        _rust.reader_queue_initial_preview(self, page, INITIAL_GPU_PREVIEW_PIXELS)

    def _poll_initial_previews(self):
        reader_poll_initial_previews(self, time.monotonic, _raster_pixmap,
                                     GPU_EXPENSIVE_FIRST_FRAME_FEATURES, GPU_PENDING_SCENE_REASONS,
                                     GPU_PREVIEW_PROBE_WAIT_SECONDS, GPU_PREVIEW_DIRECT_WAIT_SECONDS)

    def _discard_initial_previews(self, keep=()):
        reader_discard_initial_previews(self, keep)

    def _draw_gpu_page_preview(self, page, *, required=False):
        return _rust.reader_draw_page_preview(self, page, required, _CPU_PREVIEW_FRAME)

    def _draw_gpu_tiles(self, page, exposed):
        reader_draw_gpu_tiles(self, page, exposed)

    def _paint_gpu(self):
        if type(self._d2d_surface) is _rust.GpuSurface and not self._frames.begin(self._d2d_surface):
            return
        reader_paint_gpu(self, reader_background, _CPU_PREVIEW_FRAME,
                         _WAITING_GPU_FRAME, CPU_RASTER_SCENE_FEATURES)
        if self._frames.pending:
            self._frames.record_pages(self._rasterized_pages)

    def paintEvent(self, event):
        reader_paint_event(self, event, super().paintEvent)

    def _finish_initial_gpu_frame(self):
        if not self._frames.pending:
            _rust.reader_finish_initial_frame(self)

    def _verify_gpu(self):
        _rust.reader_verify_gpu(self, QWidget)

    def render_document(self, document, pages, active_page):
        if document is not self._document:
            reason = getattr(document, "_gpu_cpu_reason", None)
            restore = getattr(self, "_gpu_restore", None)
            if reason and self._d2d_requested:
                self._backend_failure = reason
                self._gpu_restore = self._render_mode
                self._d2d_hardware_requested = False
                _rust.reader_release_d2d(self, True)
                QTimer.singleShot(0, self._install_cpu_viewport)
            elif not reason and restore:
                self._gpu_restore = None
                self._configure_render_backend(restore, opengl_allowed(restore))
        reader_render_document(self, document, pages, active_page, os.path)

    def page_rotation(self, page):
        return self._rotations.get(page, 0)

    def displayed_page_size(self, document, page):
        return _rust.reader_displayed_page_size(self, document, page)

    def rotate_page_view(self, page, degrees):
        """Rotate display geometry only, leaving the PDF history untouched."""
        reader_rotate_page(self, page, degrees)

    def _page_layout(self, zoom):
        return _rust.reader_page_layout(self, zoom)

    def _layout_pages(self, *, notify=True):
        reader_layout_pages(self, notify, QTransform, QRectF, QPixmap)

    def _apply_preview_zoom(
            self, zoom, position=None, anchor=_CURRENT_ZOOM_ANCHOR, *, keep_sharp_refine=False):
        reader_apply_preview_zoom(self, zoom, position, anchor, _CURRENT_ZOOM_ANCHOR,
                                  keep_sharp_refine)

    def preview_zoom(self, zoom, position=None):
        self._ui_dispatch.zoom()
        reader_preview_zoom(self, zoom, position)

    def _start_zoom_animation(self, zoom, position=None):
        self._ui_dispatch.zoom()
        reader_start_zoom_animation(self, zoom, position, time.monotonic)

    def _animate_zoom_step(self):
        self._ui_dispatch.zoom()
        reader_animate_zoom(self, time.monotonic(), ZOOM_ANIMATION_DURATION_SECONDS,
                            ZOOM_ANIMATION_FRAME_MS)

    def _prepare_zoom_sharp(self):
        _rust.reader_prepare_zoom_sharp(self, QTransform, QPointF)

    def _settle_zoom_sharp(self):
        _rust.reader_settle_zoom_sharp(self)

    def _cancel_sharp_refine(self):
        self._ui_dispatch.cancel(self._dispatch_sharp, Lane.SHARP)
        _rust.reader_cancel_sharp(self)

    def _schedule_visible_sharp_refine(self):
        _rust.reader_schedule_sharp(self)

    def _start_sharp_refine(self):
        if self.sender() is self._sharp_refine_timer:
            self._ui_dispatch.post(self._dispatch_sharp, Lane.SHARP)
        else:
            self._ui_dispatch.cancel(self._dispatch_sharp, Lane.SHARP)
            _rust.reader_start_sharp(self)

    def _dispatch_sharp(self):
        if not self._sharp_refine_timer.isActive():
            _rust.reader_start_sharp(self)

    def _request_sharp(self, page, key):
        return _rust.reader_request_sharp(self, page, key)

    def _on_sharp_event(self):
        _rust.reader_sharp_event(self)

    def _update_render_preparation(self):
        _rust.reader_update_preparation(self, GPU_PENDING_SCENE_REASONS)

    def _visible_scene_rect(self):
        return self.mapToScene(self.viewport().rect()).boundingRect()

    def _visible_pages(self, exposed):
        return self._reader_layout.visible_pages(_rect_values(exposed))

    def _schedule_refine(self, delay=40):
        _rust.reader_schedule_raster_refine(self, delay)

    def _viewport_moved(self, *_args):
        _rust.reader_viewport_moved(self)

    def _cpu_tiles_needed(self, page, scene):
        return reader_cpu_tiles_needed(self, page, scene, GPU_PENDING_SCENE_REASONS)

    def _plan_tiles(self):
        if self.sender() is self._refine_timer:
            self._ui_dispatch.post(self._dispatch_tiles, Lane.SHARP)
        else:
            self._ui_dispatch.cancel(self._dispatch_tiles, Lane.SHARP)
            reader_plan_tiles(self)

    def _dispatch_tiles(self):
        if not self._refine_timer.isActive():
            reader_plan_tiles(self)

    def _render_next_tile(self):
        reader_render_next_tile(self)

    def _accept_raster_result(self, token, pixels, error):
        if error is not None:
            kind, _, target = token
            if (target not in self._page_sizes if kind == "preview" else target not in self._wanted):
                if self._pending or self._raster_previews:
                    self._tile_timer.start(0)
                return
        reader_accept_raster_result(self, token, pixels, error, _raster_pixmap)

    def _install_raster_tile(self, key, px, py, w, h, stride, samples):
        _rust.reader_install_raster_tile(self, key, px, py, w, h, stride, samples,
                                         _raster_pixmap, QRectF, TILE_CACHE_BYTES)

    def drawBackground(self, painter, exposed):
        reader_draw_background(self, painter, exposed, reader_background, QRectF, QPointF,
                               QPainter.SmoothPixmapTransform, Qt.IntersectClip, Qt.white)

    def _clear_tiles(self):
        _rust.reader_clear_tiles(self)

    def stop_rendering(self, *, keep_zoom_animation=False,
                       keep_vector_refine_worker=False, keep_sharp_refine=False):
        self._ui_dispatch.cancel(self._dispatch_tiles, Lane.SHARP)
        self._frames.epoch += 1
        self._ui_dispatch.cancel(self._dispatch_prefetch, Lane.PREFETCH)
        # Retain installed tiles for painting, invalidate only outstanding requests.
        self._wanted.clear()
        reader_stop_rendering(self, keep_zoom_animation, keep_vector_refine_worker, keep_sharp_refine)

    def clear(self):
        reader_clear_document(self, QRectF, ReaderLayout)

    def set_interaction_mode(self, mode):
        self.canvas.set_interaction_mode(mode)

    def _set_pan_position(self, x, y):
        _rust.reader_set_pan_position(self, x, y)

    def _pan_canvas(self, delta):
        _rust.reader_pan_canvas(self, delta)

    def visible_page_rect(self):
        visible = reader_visible_fraction(_rect_values(self.canvas.active_page_rect()),
                                          _rect_values(self._visible_scene_rect()))
        return None if visible is None else QRectF(*visible)

    def center_on_page_fraction(self, point):
        _rust.reader_center_on_fraction(self, point)

    def ensure_rect_visible(self, rect):
        _rust.reader_ensure_visible(self, rect, True)

    def center_on_document_point(self, point):
        _rust.reader_ensure_visible(self, point, False)

    def _forward_mouse(self, name, event):
        reader_mouse_event(self, name, event, Qt.MiddleButton, QMouseEvent, QPointF)

    def mousePressEvent(self, event):
        self._forward_mouse("mousePressEvent", event)

    def mouseMoveEvent(self, event):
        if event.buttons():
            self._ui_dispatch.interaction()
        self._forward_mouse("mouseMoveEvent", event)

    def mouseReleaseEvent(self, event):
        self._forward_mouse("mouseReleaseEvent", event)

    def mouseDoubleClickEvent(self, event):
        self._forward_mouse("mouseDoubleClickEvent", event)

    def keyPressEvent(self, event):
        if not reader_key_event(self, event, False):
            super().keyPressEvent(event)

    def keyReleaseEvent(self, event):
        if not reader_key_event(self, event, True):
            super().keyReleaseEvent(event)

    def focusOutEvent(self, event):
        reader_focus_out(self)
        super().focusOutEvent(event)

    def leaveEvent(self, event):
        reader_leave(self)
        super().leaveEvent(event)

    def contextMenuEvent(self, event):
        reader_context_menu(self, event)

    def wheelEvent(self, event):
        self._ui_dispatch.interaction()
        if not reader_wheel_event(self, event, Qt.ControlModifier, Qt.AltModifier,
                                  wheel_scroll_delta, pan_wheel_event):
            super().wheelEvent(event)

    def reset_flip(self):
        self._flip_accum = 0

    def showEvent(self, event):
        super().showEvent(event)
        reader_show(self, QTimer)

    def hideEvent(self, event):
        reader_hide(self)
        super().hideEvent(event)

    def refresh_display_density(self):
        reader_refresh_density(self)

    def resizeEvent(self, event):
        super().resizeEvent(event)
        if hasattr(self, "canvas"):
            self._viewport_moved()

    def _init_prefetch_state(self):
        _rust.reader_init_prefetch_state(self)

    def prefetch_diagnostic(self):
        return _rust.reader_prefetch_diagnostic(self)

    def _prefetch_worker_bytes(self):
        return _rust.reader_prefetch_worker_bytes(self)

    def _prefetch_worker_room(self):
        return _rust.reader_prefetch_has_worker_room(self)

    def _stop_prefetch_workers(self):
        _rust.reader_stop_prefetch_workers(self)

    def _cancel_prefetch_worker(self, page):
        _rust.reader_cancel_prefetch_worker(self, page)

    def _trim_prefetch_workers(self):
        _rust.reader_trim_prefetch_workers(self)

    @staticmethod
    def _prefetch_enabled():
        return _rust.reader_prefetch_enabled()

    def _begin_page_switch(self, document, active_page):
        _rust.reader_begin_page_switch(self, document, active_page)

    def _record_first_page_frame(self):
        _rust.reader_record_first_page_frame(self)

    def _trim_nearby_native_pages(self):
        _rust.reader_trim_nearby_native_pages(self)

    def _nearby_prefetch_window(self):
        return _rust.reader_nearby_prefetch_window(self)

    def _nearby_prefetch_pages(self):
        return _rust.reader_nearby_prefetch_pages(self)

    def _schedule_page_prefetch(self, delay=180):
        _rust.reader_schedule_page_prefetch(self, delay)

    def _pause_page_prefetch(self):
        _rust.reader_pause_page_prefetch(self)

    def _prefetch_next_page(self):
        if self.sender() is self._prefetch_timer:
            self._ui_dispatch.post(self._dispatch_prefetch, Lane.PREFETCH)
        else:
            _rust.reader_prefetch_next_page(self)

    def _dispatch_prefetch(self):
        if not self._prefetch_timer.isActive():
            _rust.reader_prefetch_next_page(self)


# ReaderPageView remains as the compatibility name used by embedded consumers
# and existing tests. Standalone reader and editor workspaces share the class,
# but each process owns its own document, timers, cache and GPU context.
TiledPageView = ReaderPageView
