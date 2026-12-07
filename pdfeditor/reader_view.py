"""Viewport-sized GPU compositor with bounded, on-demand CPU PDF tiles.

Direct2D draws supported PDF scenes; CPU tiles provide a fallback. Background
scene workers own separate PDF snapshots and never share the GUI's MuPDF state.
An isolated raster process prepares CPU previews and tiles.
"""

from collections import OrderedDict
from contextlib import contextmanager
import math
import os
import pickle
import shutil
import subprocess
import tempfile
import time
from weakref import WeakKeyDictionary

from PyQt5.QtCore import QPointF, QRectF, Qt, QTimer, pyqtSignal
from PyQt5.QtGui import (QColor, QImage, QMouseEvent, QPainter, QPixmap,
                         QTransform)
from PyQt5.QtWidgets import QApplication, QGraphicsScene, QGraphicsView, QOpenGLWidget, QWidget

from . import settings
from .theme import reader_background
from .d2d_backend import D2DSurface, probe_d2d_backend
from .reader_prefetch import ReaderPrefetchMixin
from .reader_raster import ReaderRaster
from .wheel_pan import pan_wheel_event, wheel_scroll_delta
from .zoom_limits import ZoomLimits, MAX_RASTER_SCALE
from .widgets import (EDIT_BOX_COLOR, SEARCH_COLOR, SEARCH_CUR_COLOR, SEL_COLOR,
                      PageCanvas, qimage_from_render)

TILE_PIXELS = 512
TILE_CACHE_BYTES = 64 * 1024 * 1024
PREVIEW_PIXELS = 1_000_000
INITIAL_GPU_PREVIEW_PIXELS = 1_000_000
GPU_PREVIEW_PROBE_WAIT_SECONDS = 0.15
GPU_PREVIEW_DIRECT_WAIT_SECONDS = 0.75
GPU_EXPENSIVE_FIRST_FRAME_FEATURES = frozenset(
    ("gpu-mask", "gpu-backdrop", "rgb-transparency-approximation", "cpu-island"))
GPU_FALLBACK_PREVIEW_PIXELS = 400_000
VIEWPORT_PIXELS = 6_000_000
MAX_VISIBLE_TILES = 48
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


def _axis_aligned_clip_rect(item):
    """Return a simple local rectangle that stays axis-aligned on the page."""
    transform = item.transform
    if transform is not None and (abs(transform[1]) > 1e-8 or
                                  abs(transform[2]) > 1e-8):
        return None
    points = []
    for command in item.commands:
        if command[0] in ("move", "line") and len(command) == 3:
            points.append((float(command[1]), float(command[2])))
            if len(points) > 5:
                return None
        elif command[0] != "close":
            return None
    if len(points) == 5 and points[-1] == points[0]:
        points.pop()
    if len(points) != 4 or len(set(points)) != 4:
        return None
    xs = {point[0] for point in points}
    ys = {point[1] for point in points}
    if len(xs) != 2 or len(ys) != 2:
        return None
    closed = points[1:] + points[:1]
    if any(first[0] != second[0] and first[1] != second[1]
           for first, second in zip(points, closed)):
        return None
    return min(xs), min(ys), max(xs), max(ys)


def opengl_allowed(render_mode=None):
    return (os.name == "nt" and
            os.environ.get("QT_QPA_PLATFORM", "").lower() not in ("offscreen", "minimal") and
            os.environ.get("SPDF_DISABLE_GPU", "").lower() not in ("1", "true", "yes") and
            (render_mode if render_mode is not None else settings.render_backend()) != "cpu")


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
        point = QPointF(pos)
        for page, _pixmap, rect in self._pages:
            if rect.contains(point):
                inverse, valid = self.owner._page_transforms[page].inverted()
                if valid:
                    return page, inverse.map(point)
        return None


class ReaderPageView(ZoomLimits, ReaderPrefetchMixin, QGraphicsView):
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
        self.setObjectName("documentViewport")
        self.setScene(QGraphicsScene(self))
        self.setAlignment(Qt.AlignCenter)
        self.setTransformationAnchor(QGraphicsView.NoAnchor)
        self.setResizeAnchor(QGraphicsView.NoAnchor)
        # Keep the native drawing surface the same size as the page starts or
        # stops overflowing either axis.
        self.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOn)
        self.setVerticalScrollBarPolicy(Qt.ScrollBarAlwaysOn)
        self.setViewportUpdateMode(QGraphicsView.FullViewportUpdate)
        self.setRenderHint(QPainter.SmoothPixmapTransform)
        self.zoom = 1.0
        self._flip_accum = 0
        self._document = None
        self._page_sizes = {}
        self._page_transforms = {}
        self._rotations = {}
        self._previews = {}
        self._raster_previews = {}
        self._raster_worker = ReaderRaster(self)
        self._raster_worker.ready.connect(self._accept_raster_result)
        self._initial_preview_waiting = {}
        self._initial_preview_jobs = {}
        self._initial_preview_timer = QTimer(self, interval=25)
        self._initial_preview_timer.timeout.connect(self._poll_initial_previews)
        self._gpu_cpu_preview = settings.gpu_cpu_preview()
        self._gpu_presented_pages = set()
        self._tiles = OrderedDict()
        self._tile_bytes = 0
        self._pending = []
        self._wanted = set()
        self._updating = False
        self._gpu_surface = None
        self._d2d_surface = None
        self._d2d_size = None
        self._d2d_previews = {}
        self._d2d_tiles = {}
        self._night_gpu_masks = {}
        self._night_display = None
        self._document_colors_allowed = bool(document_colors)
        self._document_night_enabled = bool(document_colors and settings.document_night()
            and QApplication.instance().property('leafletDark'))
        self._appearance_controller = None
        self._vector_pages = {}
        self._vector_viewport_pages = {}
        self._d2d_vector_paths = {}
        self._standby_gpu_scene = None
        self._gpu_overview_page = None
        self._native_retention_budget = 0
        self._reported_render_device = None
        self._rasterized_pages = {}
        self._suspended_rasterized_pages = {}
        self._tile_timer = QTimer(self)
        self._tile_timer.setSingleShot(True)
        self._tile_timer.timeout.connect(self._render_next_tile)
        self._refine_timer = QTimer(self)
        self._refine_timer.setSingleShot(True)
        self._refine_timer.timeout.connect(self._plan_tiles)
        self._vector_refine_timer = QTimer(self)
        self._vector_refine_timer.setSingleShot(True)
        self._vector_refine_timer.timeout.connect(
            self._refresh_next_vector_page)
        self._vector_refine_pages = []
        self._vector_refine_document = None
        self._vector_refine_scale = 1.0
        self._vector_refine_process = None
        self._vector_refine_job = None
        self._vector_refine_attempted = set()
        self._prefetch_attempted = set()
        self._init_prefetch_state()
        self._prefetch_timer = QTimer(self)
        self._prefetch_timer.setSingleShot(True)
        self._prefetch_timer.timeout.connect(self._prefetch_next_page)
        self._vector_refine_poll_timer = QTimer(self)
        self._vector_refine_poll_timer.setInterval(30)
        self._vector_refine_poll_timer.timeout.connect(
            self._poll_vector_refine_worker)
        self._zoom_animation_timer = QTimer(self)
        self._zoom_animation_timer.setSingleShot(True)
        self._zoom_animation_timer.setTimerType(Qt.PreciseTimer)
        self._zoom_animation_timer.timeout.connect(self._animate_zoom_step)
        self._zoom_animation_start = self.zoom
        self._zoom_animation_target = self.zoom
        self._zoom_animation_position = None
        self._zoom_animation_anchor = None
        self._zoom_animation_started = 0.0
        self._zoom_vector_headroom = WeakKeyDictionary()
        self._gpu_pan_idle_timer = QTimer(self)
        self._gpu_pan_idle_timer.setSingleShot(True)
        self._gpu_pan_idle_timer.setInterval(GPU_PAN_IDLE_MS)
        self._gpu_pan_idle_timer.timeout.connect(lambda: self.viewport().update())
        self._sharp_refine_timer = QTimer(self)
        self._sharp_refine_timer.setSingleShot(True)
        self._sharp_refine_timer.timeout.connect(self._start_sharp_refine)
        self._sharp_poll_timer = QTimer(self)
        self._sharp_poll_timer.setInterval(30)
        self._sharp_poll_timer.timeout.connect(self._poll_sharp_refine)
        self._sharp_attempted = {}
        self._sharp_pending_key = None
        self._zoom_sharp_request = None
        self._zoom_sharp_after_frame = False
        self._render_preparing = False
        self._gpu_preparation_page = None
        self._render_preparation_timer = QTimer(self, singleShot=True, interval=0)
        self._render_preparation_timer.timeout.connect(self._update_render_preparation)
        self.canvas = _ReaderCanvas(self)
        enable_opengl = opengl_allowed() if use_opengl is None else use_opengl
        render_mode = settings.render_backend() if use_opengl is None else "auto"
        self._configure_render_backend(render_mode, enable_opengl)
        self.canvas.pan_requested.connect(self._pan_canvas)
        self.horizontalScrollBar().valueChanged.connect(self._viewport_moved)
        self.verticalScrollBar().valueChanged.connect(self._viewport_moved)
        controller = getattr(QApplication.instance(), '_leaflet_theme_controller', None)
        if controller is not None and self._document_colors_allowed:
            self.bind_appearance_controller(controller)

    def bind_appearance_controller(self, controller):
        if not self._document_colors_allowed:
            return
        if controller is self._appearance_controller:
            return
        if self._appearance_controller is not None:
            self._appearance_controller.appearance_changed.disconnect(self._document_colors_changed)
        self._appearance_controller = controller
        controller.appearance_changed.connect(self._document_colors_changed)
        self._document_colors_changed()

    def _document_colors_changed(self):
        self._document_night_enabled = bool(self._document_colors_allowed and settings.document_night()
            and self._appearance_controller.dark)
        if not self._document_night_enabled:
            self._night_display = None
            self._release_night_masks()
            if self._d2d_surface is not None:
                release = getattr(self._d2d_surface, 'release_document_night', None)
                if release is not None:
                    release()
        self.viewport().update()

    def _release_night_masks(self):
        for _identity, bitmap in self._night_gpu_masks.values():
            bitmap.close()
        self._night_gpu_masks.clear()

    def _night_plan(self, page, preview):
        if not self._document_night_enabled or preview.isNull():
            return None
        if self._night_display is None:
            from .document_night import NightDisplay
            self._night_display = NightDisplay()
        return self._night_display.plan(self._document, page, preview, self._page_sizes[page])

    def _configure_render_backend(self, render_mode, enable_opengl):
        self._render_mode = render_mode
        self.apply_cpu_display_color()
        d2d = probe_d2d_backend() if enable_opengl else None
        self._backend_failure = (d2d.reason if d2d is not None and
                                 not d2d.available else "")
        self._d2d_requested = bool(
            d2d is not None and d2d.available and
            (render_mode != "gpu" or d2d.driver == "hardware"))
        self._d2d_hardware_requested = self._d2d_requested and d2d.driver == "hardware"
        if render_mode == "gpu" and not self._d2d_requested and not self._backend_failure:
            self._backend_failure = "Direct2D hardware rendering is unavailable"
        if self._d2d_requested:
            viewport = QWidget()
            viewport.setAttribute(Qt.WA_NativeWindow)
            viewport.setAttribute(Qt.WA_OpaquePaintEvent)
            viewport.setAttribute(Qt.WA_NoSystemBackground)
            self.setViewport(viewport)
        elif enable_opengl and render_mode != "gpu":
            try:
                self._gpu_surface = QOpenGLWidget()
                self.setViewport(self._gpu_surface)
            except (RuntimeError, ImportError):
                self._gpu_surface = None
                self.setViewport(QWidget())
        else:
            self.setViewport(QWidget())
        self.viewport().setObjectName("documentViewportSurface")
        self.setMouseTracking(True)
        self.canvas.refresh_cursor()

    def apply_cpu_display_color(self):
        color = settings.cpu_display_color() if self._render_mode == "cpu" else "rgb"
        if color == self._raster_worker.color_mode:
            return
        self._raster_worker.color_mode = color
        self._raster_worker.reset()
        self._previews.clear()
        self._raster_previews.clear()
        self._clear_tiles()
        self._night_display = None
        self._schedule_refine()
        self.viewport().update()

    def set_render_backend(self, mode):
        """Replace the display surface without reopening or modifying the PDF."""
        if mode not in settings.RENDER_BACKENDS:
            raise ValueError("unsupported display renderer")
        center = self.mapToScene(self.viewport().rect().center())
        document = self._document
        pages = tuple(self._page_sizes)
        active = self.canvas._active_page
        self.stop_rendering()
        self._suspended_rasterized_pages.clear()
        self._vector_refine_attempted.clear()
        self._prefetch_attempted.clear()
        self._prefetch_failures.clear()
        self._updating = True
        try:
            self._release_d2d_surface()
            self._gpu_surface = None
            self._configure_render_backend(mode, opengl_allowed(mode))
        finally:
            self._updating = False
        if document is not None:
            self.render_document(document, pages, active)
        self._updating = True
        try:
            self.centerOn(center)
            actual = self.mapToScene(self.viewport().rect().center())
            self.horizontalScrollBar().setValue(
                self.horizontalScrollBar().value() + round(center.x()-actual.x()))
            self.verticalScrollBar().setValue(
                self.verticalScrollBar().value() + round(center.y()-actual.y()))
        finally:
            self._updating = False
        if self._gpu_surface is not None:
            QTimer.singleShot(0, self._verify_gpu)
        self.viewport().update()
        self._notify_render_device()
        self.viewport_changed.emit()

    @property
    def composition_backend(self):
        if self._d2d_surface is not None:
            return "direct2d"
        return "opengl" if self._gpu_surface is not None and self._gpu_surface.isValid() else "cpu"

    @property
    def render_device(self):
        if self._d2d_surface is not None:
            return "gpu" if self._d2d_surface.info.driver == "hardware" else "cpu"
        if self._gpu_surface is not None and self._gpu_surface.isValid():
            return "gpu"
        return "cpu"

    def render_diagnostic(self, page):
        """Return the actual per-page display path for optional UI diagnostics."""
        if self._d2d_surface is not None and self.render_device != "gpu":
            return {"mode": "cpu", "reason": "Direct2D WARP",
                    "features": ()}
        if self._d2d_requested:
            scene = self._display_vector_scene(page)
            if scene is None:
                return {"mode": "pending", "reason": "scene pending",
                        "features": ()}
            if not scene.supported:
                if scene.reason in (
                        "GPU scene awaiting first frame",
                        "GPU scene deferred by complexity probe",
                        "GPU scene time budget exceeded"):
                    return {"mode": "pending", "reason": scene.reason,
                            "features": scene.features}
                return {"mode": "fallback", "reason": scene.reason,
                        "features": scene.features}
            # Decoding a source image does not rasterize PDF page content.
            # Only actual CPU-prepared drawing regions indicate mixed rendering.
            cpu_raster_features = {"raster-shading", "cpu-island", "text-raster-fallback", "raster-pattern"}
            mode = ("composite" if cpu_raster_features.intersection(scene.features)
                    else "direct")
            return {"mode": mode, "reason": "",
                    "features": scene.features}
        if self.composition_backend == "opengl":
            return {"mode": "composite", "reason": "OpenGL CPU tiles",
                    "backend_failure": self._backend_failure, "features": ()}
        return {"mode": "cpu", "reason": self._backend_failure or "PyMuPDF",
                "features": ()}

    def _vector_raster_scale(self, zoom=None):
        scale = max(1.0, (self.zoom if zoom is None else zoom) * self.viewport().devicePixelRatioF())
        bucket = 1.0
        while bucket < scale and bucket < MAX_RASTER_SCALE:
            bucket *= 2.0
        return bucket

    def _gpu_vector_page(self, document, page):
        scale = self._vector_raster_scale()
        # Never parse or extract an uncached scene before the preview is painted.
        # Even the complexity probe may traverse a large page's display list.
        cached = document.cached_gpu_vector_page(page, scale, memory_only=True)
        if cached is None and scale > 1.0:
            # Keep vector geometry immediately usable; the image refinement
            # queue replaces only resolution-dependent resources after paint.
            cached = document.cached_gpu_vector_page(page, 1.0, memory_only=True)
        if cached is not None:
            prepared = self._prefetch_ready.pop(page, None)
            if prepared is not None and prepared == (document.render_generation, id(cached)):
                self._prefetch_metrics["prefetch_hit"] += 1
            return cached
        failure = self._prefetch_failures.get(page)
        if (failure is not None and failure[0] == document.render_generation and
                failure[1] == scale):
            return failure[2]
        from .gpu_raster import VectorPage
        return VectorPage(
            False, reason="GPU scene awaiting first frame",
            features=("deferred-scene",), raster_scale=scale)

    def _gpu_scene_timeout_seconds(self):
        return (FORCED_GPU_SCENE_TIMEOUT_SECONDS
                if self._render_mode == "gpu"
                else GPU_SCENE_TIMEOUT_SECONDS)

    def _refresh_vector_page_for_zoom(self, page):
        scene = self._vector_pages.get(page)
        if self._document is None or scene is None or not scene.supported:
            return scene
        if "image-downsample" not in scene.features:
            return scene
        target_scale = self._vector_raster_scale()
        if scene.raster_scale >= target_scale:
            return scene
        refreshed = self._document.gpu_vector_page(
            page, target_scale,
            timeout_seconds=self._gpu_scene_timeout_seconds())
        if not refreshed.supported and refreshed.reason == \
                "GPU scene time budget exceeded":
            return scene
        if refreshed is not scene:
            self._discard_native_vector_page(page, preserve_overview=refreshed.supported)
        self._vector_pages[page] = refreshed
        return refreshed

    def _gpu_visible_region(self, page, padded=False, guard=False):
        transform = self._page_transforms.get(page)
        if transform is None or page not in self._page_sizes:
            return None
        inverse, valid = transform.inverted()
        if not valid:
            return None
        width, height = self._page_sizes[page]
        region = inverse.mapRect(self._visible_scene_rect()).intersected(
            QRectF(0, 0, width, height))
        if region.isEmpty():
            return None
        if padded or guard:
            # One screen on each side (3x3 screens total), bounded by a
            # 12-million-pixel projected area before page clipping.
            scale = self._vector_raster_scale()
            visible = inverse.mapRect(self._visible_scene_rect())
            pixels = max(1.0, visible.width() * visible.height() * scale * scale)
            margin = max(0.0, min(1.0, (math.sqrt(12_000_000 / pixels) - 1) / 2))
            if guard:
                margin *= .4  # Start replacement while 40% of the margin remains.
            dx, dy = visible.width() * margin, visible.height() * margin
            region = visible.adjusted(-dx, -dy, dx, dy)
            region = region.intersected(QRectF(0, 0, width, height))
        return (region.left(), region.top(), region.right(), region.bottom())

    def _viewport_scene_covers(self, page, scene, guard=False):
        coverage = getattr(scene, "viewport", None)
        visible = self._gpu_visible_region(page, guard=guard)
        return (coverage is not None and visible is not None and
                coverage[0] <= visible[0] + 1e-6 and
                coverage[1] <= visible[1] + 1e-6 and
                coverage[2] >= visible[2] - 1e-6 and
                coverage[3] >= visible[3] - 1e-6)

    def _display_vector_scene(self, page):
        detail = self._vector_viewport_pages.get(page)
        if detail is not None and self._viewport_scene_covers(page, detail):
            return detail
        return self._vector_pages.get(page)

    def _image_refinement_pending(self, page, scene):
        if ("image-downsample" not in scene.features or
                scene.raster_scale >= self._vector_raster_scale()):
            return False
        if page in self._vector_refine_pages:
            return True
        job = self._vector_refine_job
        return bool(job and job["document"] is self._document and
                    job["generation"] == self._document.render_generation and
                    job["page"] == page and not job.get("speculative") and
                    job["scale"] == self._vector_raster_scale())

    def _schedule_vector_refine(self, delay=VECTOR_SCENE_REFINE_DELAY_MS, *, guard=True):
        self._render_preparation_timer.start()
        remaining = self._vector_refine_timer.remainingTime()
        if remaining >= 0:
            delay = min(delay, remaining)  # Continuous dragging must not starve preparation.
        self._vector_refine_timer.stop()
        self._vector_refine_pages.clear()
        self._vector_refine_document = self._document
        self._vector_refine_scale = self._vector_raster_scale()
        if self._document is None or not self.isVisible():
            return
        exposed = self._visible_scene_rect()
        generation = getattr(self._document, "render_generation", 0)
        candidates = []
        for page, _preview, rect in self.canvas._pages:
            scene = self._vector_pages.get(page)
            if scene is None:
                continue
            detail = self._vector_viewport_pages.get(page)
            if (detail is not None and detail.raster_scale >= self._vector_refine_scale
                    and self._viewport_scene_covers(page, detail, guard=guard)):
                continue
            region = None
            if self._vector_refine_scale >= 4:
                region = self._gpu_visible_region(page, padded=True)
                if region is None:
                    continue
            key = ((generation, page, self._vector_refine_scale, region)
                   if region is not None else (generation, page, self._vector_refine_scale))
            deferred = (
                self._render_mode in ("auto", "gpu") and not scene.supported and
                scene.reason in GPU_PENDING_SCENE_REASONS and
                key not in self._vector_refine_attempted)
            image_refine = (
                scene.supported and "image-downsample" in scene.features and
                scene.raster_scale < self._vector_refine_scale and
                key not in self._vector_refine_attempted)
            if not deferred and not image_refine:
                continue
            candidates.append((not rect.intersects(exposed), page))
        self._vector_refine_pages = [page for _hidden, page in sorted(candidates)]
        if self._vector_refine_pages:
            self._vector_refine_timer.start(max(0, int(delay)))

    def _refresh_next_vector_page(self):
        self._render_preparation_timer.start()
        if (getattr(self, "_gpu_initial_frame_pending", False)
                or self._zoom_animation_timer.isActive()):
            # Painting will rearm the queue; do not spin while hidden/occluded.
            return
        if not self._vector_refine_pages or \
                self._document is not self._vector_refine_document or \
                self._vector_raster_scale() != self._vector_refine_scale:
            self._vector_refine_pages.clear()
            return
        if self._vector_refine_process is not None:
            if self._vector_refine_job and self._vector_refine_job.get("speculative"):
                self._stop_vector_refine_worker()
            else:
                # A foreground extraction may finish at its previous scale.
                return
        page = self._vector_refine_pages.pop(0)
        scene = self._vector_pages.get(page)
        if self._render_mode in ("auto", "gpu") and self._vector_refine_scale >= 4:
            visible = self._gpu_visible_region(page)
            current = self._vector_viewport_pages.get(page)
            if (current is None or current.raster_scale < self._vector_refine_scale or
                    not self._viewport_scene_covers(page, current)):
                if self._gpu_pan_idle_timer.isActive():
                    # Decompress at idle, just like the subsequent GPU upload.
                    if self._document.packed_gpu_viewport_scene(page, self._vector_refine_scale, visible):
                        self._vector_refine_pages.insert(0, page)
                        self._vector_refine_timer.start(self._gpu_pan_idle_timer.remainingTime() + 1)
                        return
                else:
                    restored = self._document.packed_gpu_viewport_scene(
                        page, self._vector_refine_scale, visible, restore=True)
                    if restored is not None:
                        self._install_viewport_scene(page, restored)
                        self.viewport().update()
                        if self._vector_refine_pages:
                            self._vector_refine_timer.start(0)
                        return
        if self._render_mode in ("auto", "gpu") and scene is not None and (
                (not scene.supported and scene.reason in GPU_PENDING_SCENE_REASONS) or
                (scene.supported and "image-downsample" in scene.features and
                 scene.raster_scale < self._vector_refine_scale)):
            self._start_vector_refine_worker(page)
            return
        try:
            self._refresh_vector_page_for_zoom(page)
        except Exception as error:
            self.render_failed.emit(str(error))
        self.viewport().update()
        if self._vector_refine_pages:
            self._vector_refine_timer.start(0)

    def _start_vector_refine_worker(self, page, *, speculative=False, scale=None):
        if self._document is None or (not speculative and self._vector_refine_process is not None):
            return
        if speculative:
            if page in self._prefetch_jobs or not self._prefetch_worker_room():
                return
        else:
            self._cancel_prefetch_worker(page)
        started = time.perf_counter()
        if scale is None:
            scale = self._vector_refine_scale
        generation = getattr(self._document, "render_generation", 0)
        region = (self._gpu_visible_region(page, padded=True)
                  if scale >= 4 and not speculative else None)
        key = ((generation, page, scale, region) if region is not None
               else (generation, page, scale))
        if not speculative:
            if len(self._vector_refine_attempted) >= 512:
                self._vector_refine_attempted.clear()
            self._vector_refine_attempted.add(key)
        directory = tempfile.mkdtemp(prefix="spdf-gpu-scene-")
        snapshot_path = os.path.join(directory, "page.pdf")
        result_path = os.path.join(directory, "scene.pickle")
        gpu_stage = None
        try:
            worker_page = self._document.write_gpu_page_snapshot(page, snapshot_path)
            from .paths import gpu_scene_worker_command, is_frozen, resource
            command = gpu_scene_worker_command(disk_cache=self._document.disk_render_cache)
            arguments = [snapshot_path, result_path, "--scale", str(scale),
                         "--page", str(worker_page),
                         "--timeout", str(DEFERRED_GPU_SCENE_TIMEOUT_SECONDS)]
            if ("--bridge" in command and self._d2d_surface is not None and
                    self._d2d_surface.supports_packed_images):
                arguments.append("--pack-images")
                if (not speculative and region is None and scale == 1.0 and
                        os.environ.get("LEAFLET_GPU_EARLY_UPLOAD") == "1"):
                    from .gpu_scene_stage import StagedUpload
                    gpu_stage = StagedUpload.start(self._d2d_surface, result_path)
                    if gpu_stage is not None:
                        arguments.append("--stream-resources")
            if speculative:
                arguments.extend(("--transfer-workers", "1", "--prepare-workers", "1"))
                if "--bridge" in command:
                    arguments.append("--background")
            if region is not None:
                arguments.extend(["--viewport", *(str(v) for v in region)])
            cache_key = (None if region is not None else
                         self._document.gpu_scene_disk_cache_key(page, scale))
            if cache_key:
                arguments.extend(("--disk-cache-key", cache_key))
            from .gpu_raster import can_refine_images
            base = self._vector_pages.get(page)
            if speculative and base is None:
                base = self._document.cached_gpu_vector_page(page, 1.0, memory_only=True)
            if region is None and can_refine_images(base) and base.raster_scale < scale:
                from dataclasses import replace
                from .gpu_raster import VectorImage
                # Refinement regenerates pixels; send only the scene recipe.
                recipe = replace(base, items=tuple(
                    replace(item, pixels=b"") if isinstance(item, VectorImage) else item
                    for item in base.items))
                base_path = os.path.join(directory, "base.pickle")
                with open(base_path, "wb") as stream:
                    pickle.dump(recipe, stream, protocol=pickle.HIGHEST_PROTOCOL)
                arguments.extend(["--base-scene", base_path])
            if os.environ.get("SPDF_GPU_AGGRESSIVE_BAND_MERGE", "").lower() in \
                    ("1", "true", "yes", "on"):
                arguments.append("--aggressive-band-merge")
            environment = None
            cwd = None
            development = not is_frozen()
            worker_limit = settings.render_worker_limit() if "--bridge" in command else None
            if development or worker_limit is not None:
                environment = dict(os.environ)
            if worker_limit is not None:
                configured = environment.get("LEAFLET_PREPARE_WORKERS", "")
                if len(configured) != 1 or configured not in "12345678":
                    environment["LEAFLET_PREPARE_WORKERS"] = str(worker_limit)
            if development:
                cwd = resource()
                previous = environment.get("PYTHONPATH", "")
                environment["PYTHONPATH"] = (cwd + os.pathsep + previous
                                               if previous else cwd)
            if ("--bridge" in command and
                    os.environ.get("MUPDF_MT") != "0" and
                    os.environ.get("LEAFLET_SCENE_SERVICE", "1") != "0"):
                from .native_scene_service import start_scene_job
                process = start_scene_job(
                    command + arguments, cwd=cwd, env=environment,
                    cleanup_directory=directory)
            else:
                process = subprocess.Popen(
                    command + arguments, cwd=cwd, env=environment,
                    stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                    creationflags=(getattr(subprocess, "CREATE_NO_WINDOW", 0) |
                                   (getattr(subprocess, "BELOW_NORMAL_PRIORITY_CLASS", 0)
                                    if speculative else 0)))
        except Exception as error:
            if gpu_stage is not None:
                gpu_stage.close(cleanup=directory)
            else:
                shutil.rmtree(directory, ignore_errors=True)
            if not speculative:
                if region is None:
                    self._finish_failed_vector_refine(
                        page, "GPU scene worker could not start: " + str(error))
                self.render_failed.emit(str(error))
                self.viewport().update()
            else:
                self._schedule_page_prefetch()
            if self._vector_refine_pages:
                self._vector_refine_timer.start(0)
            return
        job = {
            "document": self._document, "generation": generation,
            "page": page, "scale": scale, "directory": directory,
            "viewport": region,
            "result": result_path,
            "gpu_stage": gpu_stage,
            "disk_cache_key": cache_key,
            "speculative": speculative,
            "started": started,
            "deadline": time.monotonic() + GPU_SCENE_WORKER_TIMEOUT_SECONDS,
        }
        if speculative:
            from .reader_prefetch import PREFETCH_WORKER_RESERVE
            job.update(process=process, reservation=PREFETCH_WORKER_RESERVE)
            self._prefetch_jobs[page] = job
            self._schedule_page_prefetch(15)
        else:
            self._vector_refine_process = process
            self._vector_refine_job = job
            self._render_preparation_timer.start()
        self._vector_refine_poll_timer.start(30)

    def _poll_vector_refine_worker(self):
        self._trim_prefetch_workers()
        if self._vector_refine_process is not None and self._vector_refine_job is not None:
            self._poll_vector_refine_job(self._vector_refine_process, self._vector_refine_job)
        for job in tuple(self._prefetch_jobs.values()):
            self._poll_vector_refine_job(job["process"], job)
        if self._vector_refine_process is None and not self._prefetch_jobs:
            self._vector_refine_poll_timer.stop()

    def _install_viewport_scene(self, page, scene, *, native=None):
        from .core import _gpu_scene_upload_cost

        previous = self._vector_viewport_pages.get(page)
        cached = self._d2d_vector_paths.pop(page, None)
        if previous is not None and previous is not scene:
            if (cached is not None and cached[0] is previous and cached[3] is not None
                    and _gpu_scene_upload_cost(previous) <= self._native_retention_budget):
                self._release_standby_gpu_scene(archive=True)
                self._standby_gpu_scene = (page, cached)
                self._trim_nearby_native_pages()
                cached = None
            else:
                self._document.stash_gpu_viewport_scene(page, previous)
        if cached is not None and cached[0].viewport is None and cached[3] is not None:
            if (not self._retain_gpu_overview(page, cached)
                    and previous is None and self._standby_gpu_scene is None
                  and _gpu_scene_upload_cost(cached[0]) <= self._native_retention_budget):
                self._standby_gpu_scene = (page, cached)
                self._trim_nearby_native_pages()
                cached = None
        if cached is not None:
            self._close_native_vector_scene(cached)
        self._vector_viewport_pages[page] = scene
        if native is not None:
            self._d2d_vector_paths[page] = native

    def _draw_standby_gpu_scene(self, page):
        standby = self._standby_gpu_scene
        if (standby is None or standby[0] != page or self._zoom_animation_timer.isActive()
                or self._document_generation != self._document.render_generation):
            return None
        cached = standby[1]
        scene = cached[0]
        scale = self._vector_raster_scale()
        active = self._vector_viewport_pages.get(page)
        if (active is not None and active.raster_scale >= scale
                and self._viewport_scene_covers(page, active)):
            return None
        if scene.raster_scale < scale or not self._viewport_scene_covers(page, scene):
            return None
        if not self._d2d_surface.draw_sharp_scene(cached[3], self._retained_page_transform(page)):
            return None
        # Keep the exact same GPU output on a return pan. Drawing a CPU tile
        # first would replace even already-sharp pixels with different colors.
        self._standby_gpu_scene = None
        self._install_viewport_scene(page, scene, native=cached)
        if page in self._vector_refine_pages:
            self._vector_refine_pages.remove(page)
            self._render_preparation_timer.start()
        return scene

    def _poll_vector_refine_job(self, process, job):
        if process.poll() is None:
            if job.get("speculative"):
                from .render_memory import render_memory, MIB
                document = job["document"]
                if (document is not self._document or
                        job["generation"] != document.render_generation or
                        not self._prefetch_enabled() or not self.isVisible() or
                        render_memory().prefetch_pages == 0 or
                        document.gpu_scene_memory_budget() - document._gpu_vector_cache_bytes < 32 * MIB):
                    if job.get("page") in self._prefetch_jobs:
                        self._cancel_prefetch_worker(job["page"])
                    else:
                        self._stop_vector_refine_worker()
                    return
            if time.monotonic() < job["deadline"]:
                return
            if not job.get("terminating"):
                process.terminate()
                job["terminating"] = True
                job["deadline"] = time.monotonic() + 0.5
            else:
                process.kill()
            return
        gpu_stage = job.get("gpu_stage")
        reader = job.get("result_reader")
        if reader is None:
            if gpu_stage is not None:
                gpu_stage.seal()
                if not gpu_stage.done():
                    self._vector_refine_poll_timer.start(5)
                    return
            failure_reason = None
            if job.get("terminating"):
                failure_reason = "GPU scene worker timed out"
            elif process.returncode != 0:
                failure_reason = "GPU scene worker exited (%s)" % process.returncode
            try:
                from .scene_worker_result import SceneResultRead
                job["result_reader"] = SceneResultRead(
                    job["result"], job["directory"], failure_reason)
                self._vector_refine_poll_timer.start(5)
                return
            except RuntimeError as error:
                scene = None
                failure_reason = "GPU scene result reader could not start: " + str(error)
                shutil.rmtree(job["directory"], ignore_errors=True)
        else:
            if not reader.done():
                return
            scene, failure_reason = reader.take()
        if self._prefetch_jobs.get(job.get("page")) is job:
            self._prefetch_jobs.pop(job["page"])
        else:
            self._vector_refine_process = None
            self._vector_refine_job = None
            self._render_preparation_timer.start()
        document = job["document"]
        if "started" in job:
            self._prefetch_metrics["scene_prepare_ms"] = (
                time.perf_counter() - job["started"]) * 1000
        if job.get("speculative"):
            from .gpu_raster import VectorPage
            nearby = self._nearby_prefetch_window()
            if (document is self._document and
                    job["generation"] == document.render_generation and
                    nearby is not None and job["page"] in nearby and
                    isinstance(scene, VectorPage)):
                if scene.supported:
                    from .core import _gpu_scene_cost
                    document.reserve_gpu_scene_memory(_gpu_scene_cost(scene), self._page_sizes)
                    installed = document.install_gpu_vector_page(
                        job["page"], scene, persist=False, speculative=True)
                    if installed is not None:
                        self._prefetch_ready[job["page"]] = (job["generation"], id(installed))
                elif scene.reason.startswith("unsupported "):
                    self._prefetch_failures[job["page"]] = (
                        job["generation"], job["scale"], VectorPage(
                            False, reason=scene.reason, features=scene.features,
                            raster_scale=job["scale"]))
            self._schedule_page_prefetch()
            if self._vector_refine_pages:
                self._vector_refine_timer.start(0)
            return
        current = (document is self._document and
                   job["generation"] == getattr(
                       document, "render_generation", 0) and
                   job["page"] in self._page_sizes)
        from .gpu_raster import VectorPage
        usable = isinstance(scene, VectorPage) and scene.supported
        scale_matches = (job["scale"] == self._vector_raster_scale() or
                         (usable and
                          "image-downsample" not in scene.features))
        if usable and job.get("viewport") is not None:
            # Successful crops are replaceable; revisiting an evicted region
            # must be allowed to request it again.
            self._vector_refine_attempted.discard((
                job["generation"], job["page"], job["scale"], job["viewport"]))
        if current and usable and getattr(scene, "viewport", None) is None:
            document.install_gpu_vector_page(
                job["page"], scene, persist=not job.get("disk_cache_key"),
                background=True)
        if current and usable and scale_matches:
            if getattr(scene, "viewport", None) is not None:
                previous = self._vector_viewport_pages.get(job["page"])
                if (self._viewport_scene_covers(job["page"], scene) or
                        not self._viewport_scene_covers(job["page"], previous)):
                    self._install_viewport_scene(job["page"], scene)
            else:
                self._discard_native_vector_page(job["page"], preserve_overview=True)
                self._vector_pages[job["page"]] = scene
                if (gpu_stage is not None and gpu_stage.uploaded and
                        gpu_stage.surface is self._d2d_surface and scene.compiled_packet):
                    self._native_vector_draws(job["page"], scene, gpu_stage=gpu_stage)
            self.viewport().update()
        elif current and not usable:
            shown = self._display_vector_scene(job["page"])
            if job.get("viewport") is None or shown is None or not shown.supported:
                reason = (scene.reason if isinstance(scene, VectorPage) and scene.reason
                          else failure_reason or "GPU scene worker returned invalid result")
                self._finish_failed_vector_refine(job["page"], reason)
            # A failed image replacement must also release the old scene for
            # sharp rendering; otherwise it can remain a preview indefinitely.
            self.viewport().update()
        # A pan during extraction may have used up some of the new crop's
        # margin. If it still covers the screen, finish drawing it before
        # preparing another crop. The next pan will check the margin again.
        if gpu_stage is not None:
            gpu_stage.close()
        self._schedule_vector_refine(guard=False)
        self._schedule_page_prefetch()

    def _finish_failed_vector_refine(self, page, reason=None):
        # Keep a usable lower-resolution scene when image refinement fails.
        from .gpu_raster import VectorPage
        previous = self._vector_pages.get(page)
        if previous is None or not previous.supported:
            if reason in GPU_PENDING_SCENE_REASONS:
                # This job has finished; its failure must not look pending.
                reason = "GPU scene preparation failed: " + reason
            self._vector_pages[page] = VectorPage(
                False, reason=(reason or "GPU scene preparation failed")[:1024])
            self._schedule_refine()
            self.viewport().update()

    def _stop_vector_refine_worker(self):
        self._stop_prefetch_workers()
        self._vector_refine_poll_timer.stop()
        process = self._vector_refine_process
        job = self._vector_refine_job
        if job and job.get("speculative"):
            self._prefetch_metrics["cancelled_jobs"] += 1
            self._prefetch_attempted.discard((job["generation"], job["page"], job["scale"]))
        self._vector_refine_process = None
        self._vector_refine_job = None
        self._render_preparation_timer.start()
        self._dispose_vector_refine_job(process, job)

    def _dispose_vector_refine_job(self, process, job):
        gpu_stage = job.get("gpu_stage") if job is not None else None
        if gpu_stage is not None:
            gpu_stage.seal()
        if job is not None and job.get("result_reader") is not None:
            # The background reader owns its files until decoding finishes.
            job["result_reader"].cancel()
            if gpu_stage is not None:
                gpu_stage.close()
            return
        if process is not None and process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=0.2)
            except subprocess.TimeoutExpired:
                process.kill()
                try:
                    process.wait(timeout=0.2)
                except subprocess.TimeoutExpired:
                    pass
        if gpu_stage is not None:
            gpu_stage.close(cleanup=job["directory"])
        elif job is not None:
            shutil.rmtree(job["directory"], ignore_errors=True)

    def rasterization_device(self, page):
        """Last completed page frame, not the device used to composite tiles.

        Decoding embedded images is not PDF rasterization. Only raster shading
        and CPU composition islands require CPU page-content rasterization.
        """
        if self._d2d_surface is None:
            return self._suspended_rasterized_pages.get(page, "CPU")
        if self.render_device != "gpu":
            return "CPU"
        return self._rasterized_pages.get(page, self._suspended_rasterized_pages.get(page, "CPU"))

    def _notify_render_device(self):
        device = self.render_device
        state = (device, tuple(sorted(self._rasterized_pages.items())))
        if state != self._reported_render_device:
            self._reported_render_device = state
            self.render_device_changed.emit(device)

    def _ensure_d2d(self):
        if not self._d2d_requested or self._d2d_surface is not None or not self.isVisible():
            return
        ratio = max(1.0, self.viewport().devicePixelRatioF())
        self._d2d_surface = D2DSurface(
            int(self.viewport().winId()),
            round(self.viewport().width() * ratio),
            round(self.viewport().height() * ratio),
            96.0 * ratio)
        self._d2d_size = (self.viewport().size(), ratio)
        self._notify_render_device()

    def _release_d2d_surface(self, *, disable=False):
        self._release_night_masks()
        self._cancel_sharp_refine()
        self._sharp_attempted.clear()
        for _key, bitmap in tuple(self._d2d_previews.values()):
            bitmap.close()
        for _key, bitmap in tuple(self._d2d_tiles.values()):
            bitmap.close()
        self._clear_native_vector_scenes(archive_standby=True)
        self._d2d_previews.clear()
        self._d2d_tiles.clear()
        if self._d2d_surface is not None:
            self._d2d_surface.close()
            self._d2d_surface = None
        self._d2d_size = None
        if disable:
            self._d2d_requested = False
            self._suspended_rasterized_pages.clear()
            self._render_preparation_timer.start()
            QTimer.singleShot(0, self._schedule_refine)
        self._rasterized_pages.clear()
        self._notify_render_device()

    def _discard_native_vector_page(self, page, *, preserve_overview=False):
        cached = self._d2d_vector_paths.pop(page, None)
        if cached is not None:
            if preserve_overview:
                self._retain_gpu_overview(page, cached)
            self._close_native_vector_scene(cached)

    def _retain_gpu_overview(self, page, cached):
        scene, _draws, _resources, retained = cached
        if (self._d2d_surface is None or retained is None or scene.viewport is not None
                or "rgb-transparency-approximation" not in scene.features):
            return False
        if not self._d2d_surface.retain_scene_overview(retained):
            return False
        # Retain the GPU bitmap across scene replacement. Native scene
        # resources can be released while the next exact frame is prepared.
        self._gpu_overview_page = page
        return True

    @staticmethod
    def _close_native_vector_scene(cached):
        _scene, _draws, resources, retained = cached
        if retained is not None:
            retained.close()
        for resource in resources:
            resource.close()

    def _release_standby_gpu_scene(self, *, archive=False):
        if self._standby_gpu_scene is not None:
            page, cached = self._standby_gpu_scene
            self._standby_gpu_scene = None
            if (archive and cached[0].viewport is not None and self._document is not None
                    and self._document_generation == self._document.render_generation):
                self._document.stash_gpu_viewport_scene(page, cached[0])
            self._close_native_vector_scene(cached)

    def _release_gpu_overview(self):
        if self._gpu_overview_page is not None:
            self._gpu_overview_page = None
            if self._d2d_surface is not None:
                self._d2d_surface.retain_scene_overview()

    def _clear_native_vector_scenes(self, *, archive_standby=False):
        self._release_standby_gpu_scene(archive=archive_standby)
        self._release_gpu_overview()
        for cached in self._d2d_vector_paths.values():
            self._close_native_vector_scene(cached)
        self._d2d_vector_paths.clear()

    @staticmethod
    def _bitmap_bytes(pixmap):
        image = pixmap.toImage().convertToFormat(QImage.Format_ARGB32_Premultiplied)
        bits = image.constBits()
        bits.setsize(image.byteCount())
        return bytes(bits), image.width(), image.height(), image.bytesPerLine()

    def _native_bitmap(self, cache, key, pixmap):
        identity = pixmap.cacheKey()
        cached = cache.get(key)
        if cached is not None and cached[0] == identity and not cached[1].closed:
            return cached[1]
        if cached is not None:
            cached[1].close()
        pixels, width, height, stride = self._bitmap_bytes(pixmap)
        bitmap = self._d2d_surface.create_bitmap_bgra(pixels, width, height, stride)
        cache[key] = (identity, bitmap)
        return bitmap

    def _set_page_transform(self, transform):
        viewport_origin = self.mapFromScene(QPointF(0, 0))
        self._d2d_surface.set_transform(
            transform.m11(), transform.m12(), transform.m21(), transform.m22(),
            transform.dx() + viewport_origin.x(), transform.dy() + viewport_origin.y())

    def _set_item_transform(self, page_transform, item_transform):
        if item_transform is None:
            self._set_page_transform(page_transform)
            return
        ia, ib, ic, id_, ie, iff = item_transform
        pa, pb = page_transform.m11(), page_transform.m12()
        pc, pd = page_transform.m21(), page_transform.m22()
        pe, pf = page_transform.dx(), page_transform.dy()
        viewport_origin = self.mapFromScene(QPointF(0, 0))
        self._d2d_surface.set_transform(
            pa * ia + pc * ib,
            pb * ia + pd * ib,
            pa * ic + pc * id_,
            pb * ic + pd * id_,
            pa * ie + pc * iff + pe + viewport_origin.x(),
            pb * ie + pd * iff + pf + viewport_origin.y())

    def _native_vector_draws(self, page, scene, *, gpu_stage=None):
        cached = self._d2d_vector_paths.get(page)
        if cached is not None and cached[0] is scene and \
                all(not path.closed for path in cached[2]) and \
                (cached[3] is None or not cached[3].closed):
            self._d2d_vector_paths.pop(page)
            self._d2d_vector_paths[page] = cached
            return cached[1]
        if cached is not None:
            self._close_native_vector_scene(cached)
        if scene.compiled_packet:
            width, height = (self._page_sizes[page] if page in self._page_sizes
                             else self._document.page_size(page))
            retained = gpu_stage.create_scene(scene, width, height) if gpu_stage else None
            if retained is None:
                if gpu_stage is not None:
                    return ()
                retained = self._d2d_surface.create_rust_scene(scene, width, height)
            draws = range(scene.command_count)
            self._d2d_vector_paths[page] = (scene, draws, (), retained)
            return draws
        from .gpu_raster import (ClipPop, ClipPush, ClipStrokePush, GroupPop,
                                 GroupPush, MaskBegin, MaskEnd, VectorImage,
                                 VectorLinearGradient, VectorPath,
                                 VectorRadialGradient)

        items = scene.drawables
        unique = {}
        bitmaps = {}
        stroke_styles = {}
        auxiliary = set()
        native_items = []
        for item in items:
            if isinstance(item, (ClipPop, GroupPush, GroupPop,
                                 MaskBegin, MaskEnd)):
                native_items.append(None)
                continue
            if isinstance(item, VectorImage):
                key = (id(item.pixels), item.width, item.height, item.stride)
                bitmap = bitmaps.get(key)
                if bitmap is None:
                    bitmap = self._d2d_surface.create_bitmap_bgra(
                        item.pixels, item.width, item.height, item.stride)
                    bitmaps[key] = bitmap
                native_items.append(bitmap)
                continue
            if isinstance(item, (VectorLinearGradient, VectorRadialGradient)):
                native_items.append(self._d2d_surface.create_path(
                    item.commands, even_odd=item.even_odd))
                continue
            if isinstance(item, ClipStrokePush):
                key = (getattr(item.commands, 'native_key', item.commands), False)
                source = unique.get(key)
                if source is None:
                    source = self._d2d_surface.create_path(item.commands)
                    unique[key] = source
                    auxiliary.add(source)
                native_style = None
                if item.stroke_style is not None:
                    native_style = stroke_styles.get(item.stroke_style)
                    if native_style is None:
                        native_style = self._d2d_surface.create_stroke_style(
                            item.stroke_style)
                        stroke_styles[item.stroke_style] = native_style
                        auxiliary.add(native_style)
                native_items.append(self._d2d_surface.create_stroked_path(
                    source, item.stroke_width, native_style))
                continue
            key = (getattr(item.commands, 'native_key', item.commands), item.even_odd)
            path = unique.get(key)
            if path is None:
                path = self._d2d_surface.create_path(
                    item.commands, even_odd=item.even_odd)
                unique[key] = path
            native_items.append(path)
        resources = {resource for resource in native_items
                     if resource is not None} | auxiliary
        draws = []
        composite_groups = any(
            isinstance(item, MaskBegin) or
            (isinstance(item, GroupPush) and
             (item.blend_mode or item.knockout or not item.isolated)) for item in items)
        composite_clips = set()
        if composite_groups:
            open_clips = []
            for position, item in enumerate(items):
                if isinstance(item, (ClipPush, ClipStrokePush)):
                    open_clips.append(position)
                    continue
                if isinstance(item, MaskBegin):
                    composite_clips.update(
                        opener for opener in open_clips
                        if opener is not None)
                    # MaskEnd turns the capture into a clip that is closed by
                    # the following ClipPop, just like an explicit clip push.
                    open_clips.append(None)
                    continue
                if isinstance(item, GroupPush):
                    # A composite target cannot be entered while an ordinary
                    # Direct2D layer is open. Only clips that actually enclose
                    # the target switch need the more expensive bitmap-backed
                    # clip group; unrelated clips stay as native layers.
                    composite_clips.update(
                        opener for opener in open_clips
                        if opener is not None)
                    continue
                if isinstance(item, ClipPop) and open_clips:
                    open_clips.pop()
        axis_clips = {}
        if self._render_mode in ("auto", "gpu"):
            axis_clips = {
                position: rect
                for position, item in enumerate(items)
                if position not in composite_clips and
                isinstance(item, ClipPush) and
                (rect := _axis_aligned_clip_rect(item)) is not None
            }
        clip_groups = []
        index = 0
        while index < len(items):
            item = items[index]
            if isinstance(item, (ClipPush, ClipStrokePush)):
                composite_clip = index in composite_clips
                axis_rect = axis_clips.get(index)
                clip_kind = ("group" if composite_clip else
                             "axis" if axis_rect is not None else "path")
                clip_groups.append(clip_kind)
                kind = ("clip_group_push" if composite_clip else
                        "rect_clip_push" if axis_rect is not None else
                        "clip_push")
                values = ((item.transform, axis_rect)
                          if axis_rect is not None else (item.transform,))
                draws.append((kind, native_items[index], *values))
                index += 1
                continue
            if isinstance(item, ClipPop):
                clip_kind = clip_groups.pop()
                kind = ("clip_group_pop" if clip_kind == "group" else
                        "rect_clip_pop" if clip_kind == "axis" else
                        "clip_pop")
                draws.append((kind, None))
                index += 1
                continue
            if isinstance(item, GroupPush):
                if composite_groups:
                    draws.append(("composite_push", item.blend_mode,
                                  item.opacity, item.knockout, item.isolated))
                else:
                    draws.append(("group_push", item.opacity))
                index += 1
                continue
            if isinstance(item, GroupPop):
                draws.append(("composite_pop" if composite_groups else "group_pop", None))
                index += 1
                continue
            if isinstance(item, MaskBegin):
                kind = "composite_mask_begin" if composite_groups else "mask_begin"
                draws.append((kind, item.area, item.luminosity,
                              item.background_argb))
                index += 1
                continue
            if isinstance(item, MaskEnd):
                clip_groups.append("group" if composite_groups else "path")
                kind = "composite_mask_end" if composite_groups else "mask_end"
                draws.append((kind, item.transfer))
                index += 1
                continue
            if isinstance(item, VectorImage):
                draws.append(("image", native_items[index], item.opacity,
                              item.transform, item.interpolate))
                index += 1
                continue
            if isinstance(item, VectorLinearGradient):
                draws.append(("linear_gradient", native_items[index],
                              item.start, item.end, item.stops,
                              item.transform))
                index += 1
                continue
            if isinstance(item, VectorRadialGradient):
                draws.append(("radial_gradient", native_items[index],
                              item.center, item.origin, item.radius,
                              item.stops, item.transform))
                index += 1
                continue
            if not isinstance(item, VectorPath):
                raise ValueError("unsupported Direct2D scene item")
            if item.groupable and item.transform is not None and \
                    item.fill_argb is not None and \
                    item.stroke_argb is None:
                end = index + 1
                while end < len(items):
                    candidate = items[end]
                    if not isinstance(candidate, VectorPath) or \
                            not candidate.groupable or \
                            candidate.transform is None or \
                            candidate.fill_argb != item.fill_argb or \
                            candidate.stroke_argb is not None or \
                            candidate.even_odd != item.even_odd:
                        break
                    end += 1
                group = self._d2d_surface.create_geometry_group(
                    [(native_items[position], items[position].transform)
                     for position in range(index, end)],
                    even_odd=item.even_odd)
                resources.add(group)
                draws.append(("path", group, item.fill_argb, None,
                              item.stroke_width, None, None))
                index = end
                continue
            native_style = None
            if item.stroke_style is not None:
                native_style = stroke_styles.get(item.stroke_style)
                if native_style is None:
                    native_style = self._d2d_surface.create_stroke_style(
                        item.stroke_style)
                    stroke_styles[item.stroke_style] = native_style
                    resources.add(native_style)
            draws.append(("path", native_items[index], item.fill_argb,
                          item.stroke_argb, item.stroke_width, item.transform,
                          native_style))
            index += 1
        draws = tuple(draws)
        retained = None
        if getattr(type(self._d2d_surface), "supports_retained_scenes", False):
            width, height = self._page_sizes[page]
            retained = self._d2d_surface.create_scene(width, height, draws)
        self._d2d_vector_paths[page] = (scene, draws, resources, retained)
        return draws

    def _retained_page_transform(self, page):
        return self._native_page_transform(
            self._page_transforms[page], self.mapFromScene(QPointF(0, 0)))

    def _native_page_transform(self, matrix, origin):
        ratio = max(1.0, self.viewport().devicePixelRatioF())
        # Cache phases stay identical across one-pixel scroll steps on HiDPI.
        return (matrix.m11(), matrix.m12(), matrix.m21(), matrix.m22(),
                round((matrix.dx() + origin.x()) * ratio) / ratio,
                round((matrix.dy() + origin.y()) * ratio) / ratio)

    def apply_render_cache_settings(self):
        from .render_memory import invalidate_render_memory
        invalidate_render_memory()
        if self._document is not None:
            self._document.trim_gpu_scene_memory(self._page_sizes)
            self._trim_nearby_native_pages()

    def set_gpu_cpu_preview(self, enabled):
        self._gpu_cpu_preview = enabled
        if enabled and self._d2d_hardware_requested:
            for page in self._page_sizes:
                self._schedule_initial_preview(page)
        elif not enabled:
            self._discard_initial_previews()
        self.viewport().update()

    def _allow_initial_cpu_preview(self, page):
        surface = self._d2d_surface
        if surface is not None and surface.info.driver != "hardware":
            return True
        return self._gpu_cpu_preview and page not in self._gpu_presented_pages

    def _draw_initial_page_without_preview(self, page):
        self._set_page_transform(self._page_transforms[page])
        width, height = self._page_sizes[page]
        self._d2d_surface.fill_rect(0, 0, width, height, 0xffffffff)
        return _WAITING_GPU_FRAME

    def _zoom_vector_limits(self, scene):
        if (scene.viewport is not None or not scene.compiled_packet
                or scene.features != ("rust-compiler",)):
            return False, False
        commands, size = scene.command_count, len(scene.compiled_packet)
        if commands <= ZOOM_DIRECT_MAX_COMMANDS and size <= ZOOM_DIRECT_MAX_PACKET_BYTES:
            return True, False
        adaptive = (commands <= ZOOM_ADAPTIVE_MAX_COMMANDS
                    and size <= ZOOM_ADAPTIVE_MAX_PACKET_BYTES
                    and self._d2d_surface.info.driver == "hardware")
        return False, adaptive

    def _has_zoom_vector_headroom(self, retained, requested_zoom):
        sample = self._zoom_vector_headroom.get(retained)
        if sample is None:
            return False
        size, zoom = sample
        # Allow a wheel step beyond the scale we measured. A much larger jump
        # can change which geometry Direct2D needs to replay.
        return size == self._d2d_size and requested_zoom <= zoom * 1.25

    def _record_zoom_vector_frame(self, retained_scenes, seconds):
        for retained in retained_scenes:
            if seconds >= ZOOM_ADAPTIVE_SLOW_SECONDS:
                self._zoom_vector_headroom.pop(retained, None)
            elif (seconds <= ZOOM_ADAPTIVE_FAST_SECONDS
                    or self._has_zoom_vector_headroom(retained, self.zoom)):
                size, zoom = self._zoom_vector_headroom.get(retained, (None, 0))
                self._zoom_vector_headroom[retained] = (
                    self._d2d_size, max(zoom, self.zoom) if size == self._d2d_size else self.zoom)

    def _draw_vector_page(self, page, scene):
        page_transform = self._page_transforms[page]
        scale = self._vector_raster_scale()
        cached = self._d2d_vector_paths.get(page)
        animating = self._zoom_animation_timer.isActive()
        small, adaptive = self._zoom_vector_limits(scene)
        allow_cpu = self._allow_initial_cpu_preview(page)
        if (animating and cached is not None and cached[0] is scene
                and cached[3] is not None and not cached[3].closed
                and (small or (adaptive and self._has_zoom_vector_headroom(
                    cached[3], max(self._zoom_animation_start, self._zoom_animation_target))))):
            # Draw the original vectors at the current animation scale.
            # Reuse the uploaded scene so the animation never waits for import.
            self._d2d_surface.draw_scene(
                cached[3], self._retained_page_transform(page), reuse_groups=True)
            return cached[3] if adaptive else None
        if animating and self._draw_cached_gpu_preview(page):
            return
        if ((animating and (adaptive or cached is None or cached[0] is not scene
                                or len(cached[1]) >= 256))
                or (self._gpu_pan_idle_timer.isActive() and
                    (cached is None or cached[0] is not scene))):
            if not animating and self._draw_cached_gpu_preview(page):
                return
            if allow_cpu:
                return self._draw_d2d_page_preview(page)
            if page not in self._gpu_presented_pages:
                return self._draw_initial_page_without_preview(page)
        if (scale >= 4 and cached is not None and getattr(cached[0], "viewport", None) is not None
                and cached[0] is not scene
                and not animating
                and self._image_refinement_pending(page, scene)):
            # A long pan can leave the current crop while the next crop is
            # compiling. Keep the old GPU resources and avoid uploading a
            # whole-page scene that would only display its preview.
            if self._draw_cached_gpu_preview(page):
                return
            if allow_cpu:
                return self._draw_d2d_page_preview(page)
        draws = self._native_vector_draws(page, scene)
        retained = self._d2d_vector_paths[page][3]
        if retained is not None:
            transform = self._retained_page_transform(page)
            # ColorDodge highlights can look different in a scaled preview.
            # Keep one complete frame until its replacement covers the view.
            show_partial = not animating and "rgb-transparency-approximation" not in scene.features
            if not animating and self._d2d_surface.draw_sharp_scene(retained, transform):
                # Refresh the off-screen margin before scrolling exposes a
                # gap. Native code declines work while the guard still fits.
                key = (retained, transform, self._d2d_size)
                if (not self._sharp_poll_timer.isActive() and
                        self._sharp_attempted.get(page) != key and
                        not self._sharp_refine_timer.isActive()):
                    self._sharp_refine_timer.start(0)
                return
            if not animating and len(draws) >= 256:
                key = (retained, transform, self._d2d_size)
                fresh = self._sharp_attempted.get(page) != key
                waiting = self._sharp_pending_key == (page, key)
                image_refining = self._image_refinement_pending(page, scene)
                if fresh or waiting or image_refining:
                    # Render the final-scale atlas once in the GPU worker.
                    # Replaying a coarse page here would delay that job and
                    # repeat the poster's expensive transparency composition.
                    preview = self._draw_cached_gpu_preview(page)
                    frame = None
                    # At the same pixel scale an integer pan can reuse the
                    # opaque overlap even if no preview covers the new strip.
                    overlap = (not preview and not image_refining and page in self._gpu_presented_pages and
                               self._d2d_surface.draw_sharp_partial(retained, transform))
                    if overlap:
                        if fresh:
                            self._schedule_visible_sharp_refine()
                        return
                    if not preview and {"gpu-mask", "gpu-backdrop",
                            "rgb-transparency-approximation", "cpu-island"}.intersection(scene.features):
                        if allow_cpu:
                            frame = self._draw_d2d_page_preview(page)
                            preview = True
                        elif page not in self._gpu_presented_pages:
                            frame = self._draw_initial_page_without_preview(page)
                            preview = True
                    if preview:
                        if show_partial and frame is not _WAITING_GPU_FRAME:
                            self._d2d_surface.draw_sharp_partial(retained, transform)
                        if fresh and not image_refining:
                            self._schedule_visible_sharp_refine()
                        return frame
            self._d2d_surface.draw_scene(retained, transform, reuse_groups=True)
            if show_partial:
                self._d2d_surface.draw_sharp_partial(retained, transform)
            if not animating and not self._sharp_poll_timer.isActive():
                if not self._sharp_refine_timer.isActive():
                    self._sharp_refine_timer.start(90)
            return retained if adaptive else None
        width, height = self._page_sizes[page]
        self._d2d_surface.fill_rect(0, 0, width, height, 0xffffffff)
        for kind, resource, *values in draws:
            if kind == "clip_group_push":
                self._set_item_transform(page_transform, values[0])
                self._d2d_surface.begin_clip_group(resource)
                continue
            if kind == "clip_group_pop":
                self._d2d_surface.end_clip_group()
                continue
            if kind == "rect_clip_push":
                # Retained ABI v19 scenes use an axis-aligned clip. Keep the
                # direct fallback on the exact geometry path.
                self._set_item_transform(page_transform, values[0])
                self._d2d_surface.push_clip_path(resource)
                continue
            if kind == "rect_clip_pop":
                self._d2d_surface.pop_clip()
                continue
            if kind == "clip_push":
                self._set_item_transform(page_transform, values[0])
                self._d2d_surface.push_clip_path(resource)
                continue
            if kind == "clip_pop":
                self._d2d_surface.pop_clip()
                continue
            if kind == "group_push":
                self._set_item_transform(page_transform, None)
                self._d2d_surface.push_opacity_layer(resource)
                continue
            if kind == "group_pop":
                self._d2d_surface.pop_layer()
                continue
            if kind == "composite_push":
                self._d2d_surface.begin_composite_group(
                    resource, values[0], values[1], values[2])
                continue
            if kind == "composite_pop":
                self._d2d_surface.end_composite_group()
                continue
            if kind in ("mask_begin", "composite_mask_begin"):
                area, luminosity, background_argb = resource, *values
                self._set_item_transform(page_transform, None)
                begin_mask = (self._d2d_surface.begin_composite_mask
                              if kind == "composite_mask_begin"
                              else self._d2d_surface.begin_mask)
                begin_mask(area, luminosity, background_argb)
                continue
            if kind in ("mask_end", "composite_mask_end"):
                self._d2d_surface.set_transform(1, 0, 0, 1, 0, 0)
                if kind == "composite_mask_end":
                    self._d2d_surface.end_composite_mask(resource)
                else:
                    self._d2d_surface.end_mask(resource)
                continue
            if kind == "image":
                opacity, transform, interpolate = values
                self._set_item_transform(page_transform, transform)
                self._d2d_surface.draw_bitmap(
                    resource, 0, 0, 1, 1, opacity, interpolate=interpolate)
                continue
            if kind == "linear_gradient":
                start, end, stops, transform = values
                self._set_item_transform(page_transform, transform)
                self._d2d_surface.fill_linear_gradient(
                    resource, start, end, stops)
                continue
            if kind == "radial_gradient":
                center, origin, radius, stops, transform = values
                self._set_item_transform(page_transform, transform)
                self._d2d_surface.fill_radial_gradient(
                    resource, center, origin, radius, stops)
                continue
            fill_argb, stroke_argb, stroke_width, transform, stroke_style = \
                values
            self._set_item_transform(page_transform, transform)
            if fill_argb is not None:
                self._d2d_surface.fill_path(resource, fill_argb)
            if stroke_argb is not None:
                if stroke_style is None:
                    self._d2d_surface.stroke_path(
                        resource, stroke_argb, stroke_width)
                else:
                    self._d2d_surface.stroke_path(
                        resource, stroke_argb, stroke_width, stroke_style)
        self._set_page_transform(page_transform)

    def _draw_d2d_overlays(self):
        controller = getattr(self, "object_controller", None)
        if controller is not None:
            controller.paint_native(self._d2d_surface)
        canvas = self.canvas
        for rects, color in ((canvas._search_rects, SEARCH_COLOR),
                             (canvas._sel_rects, SEL_COLOR)):
            for rect in rects:
                self._d2d_surface.fill_rect(
                    rect.left(), rect.top(), rect.right(), rect.bottom(), color.rgba())
        if canvas._search_cur is not None:
            rect = canvas._search_cur
            self._d2d_surface.fill_rect(
                rect.left(), rect.top(), rect.right(), rect.bottom(),
                SEARCH_CUR_COLOR.rgba())
        for rect in canvas._edit_boxes:
            self._d2d_surface.stroke_rect(
                rect.left(), rect.top(), rect.right(), rect.bottom(),
                EDIT_BOX_COLOR.rgba(), 1.0 / max(0.1, self.zoom))

    def _draw_cached_gpu_preview(self, page):
        transform = self._retained_page_transform(page)
        standby = self._standby_gpu_scene
        candidates = (self._d2d_vector_paths.get(page), standby[1] if standby and standby[0] == page else None)
        for cached in candidates:
            if cached is None or cached[3] is None:
                continue
            scene = cached[0]
            if scene.viewport is not None and not self._viewport_scene_covers(page, scene):
                continue
            if self._d2d_surface.draw_scene_preview(cached[3], transform):
                return True
        return (self._gpu_overview_page == page and
                self._d2d_surface.draw_scene_preview(None, transform))

    def _page_preview(self, page):
        preview = self._previews.get(page)
        if preview is not None:
            return preview
        token = ("preview", self._document.render_generation, page)
        if page not in self._initial_preview_jobs and self._raster_worker.request != token:
            w, h = self._page_sizes[page]
            pixels = GPU_FALLBACK_PREVIEW_PIXELS if self._d2d_requested else PREVIEW_PIXELS
            if page not in self._raster_previews:
                self._raster_previews[page] = min(0.75, math.sqrt(pixels / max(1, w * h)))
            if self._raster_worker.request is None and not self._tile_timer.isActive():
                self._tile_timer.start(0)
        return QPixmap()

    def _schedule_initial_preview(self, page):
        if (page in self._previews or page in self._initial_preview_jobs
                or not self._allow_initial_cpu_preview(page)):
            return
        self._initial_preview_waiting.setdefault(page, (time.monotonic(), None))
        if not self._initial_preview_timer.isActive():
            self._initial_preview_timer.start()

    def _initial_preview_route(self, page):
        job = self._vector_refine_job
        if (job is None or job["document"] is not self._document
                or job["generation"] != self._document_generation or job["page"] != page):
            return None
        result = job.get("result")
        if result:
            try:
                with open(os.path.splitext(result)[0] + ".preview", "rb") as stream:
                    route = stream.read(1)
            except OSError:
                return None
            if route in (b"g", b"c"):
                return route
        return None

    def _queue_initial_preview(self, page):
        from .sidebar_thumbnail_worker import submit

        w, h = self._page_sizes[page]
        scale = min(2.0, math.sqrt(INITIAL_GPU_PREVIEW_PIXELS / max(1, w * h)))
        try:
            job = submit(self._document, page, scale, cache_reader_preview=True)
        except (OSError, RuntimeError):
            return
        if job is not None:
            self._initial_preview_jobs[page] = job

    def _poll_initial_previews(self):
        for page, (started, route) in tuple(self._initial_preview_waiting.items()):
            if (self._document is None or page not in self._page_sizes
                    or not self._allow_initial_cpu_preview(page) or page in self._previews):
                del self._initial_preview_waiting[page]
                continue
            scene = self._vector_pages.get(page)
            if scene is not None:
                if scene.supported:
                    if (scene.command_count <= 2_048 and len(scene.compiled_packet or b"") <= 4 * 1024 * 1024
                            and GPU_EXPENSIVE_FIRST_FRAME_FEATURES.isdisjoint(scene.features)):
                        del self._initial_preview_waiting[page]
                        continue
                    route = b"c"
                elif scene.reason not in GPU_PENDING_SCENE_REASONS:
                    del self._initial_preview_waiting[page]
                    continue  # The required CPU rendering path now owns this page.
            if route is None:
                route = self._initial_preview_route(page)
                self._initial_preview_waiting[page] = (started, route)
            delay = (GPU_PREVIEW_DIRECT_WAIT_SECONDS if route == b"g"
                     else GPU_PREVIEW_PROBE_WAIT_SECONDS)
            if route == b"c" or time.monotonic() - started >= delay:
                del self._initial_preview_waiting[page]
                self._queue_initial_preview(page)

        updated = False
        for page, job in tuple(self._initial_preview_jobs.items()):
            if not job.done():
                continue
            del self._initial_preview_jobs[page]
            if (self._document is None or self._document_generation != self._document.render_generation
                    or page not in self._page_sizes or page in self._previews
                    or not self._allow_initial_cpu_preview(page)):
                continue
            try:
                pixels = job.result()
            except Exception:
                continue
            self._previews[page] = QPixmap.fromImage(qimage_from_render(*pixels))
            updated = True
        if not self._initial_preview_jobs and not self._initial_preview_waiting:
            self._initial_preview_timer.stop()
        if updated:
            self.viewport().update()

    def _discard_initial_previews(self, keep=()):
        for page in tuple(self._initial_preview_waiting):
            if page not in keep:
                del self._initial_preview_waiting[page]
        for page in tuple(self._initial_preview_jobs):
            if page not in keep:
                self._initial_preview_jobs.pop(page).cancel()
        if not self._initial_preview_jobs and not self._initial_preview_waiting:
            self._initial_preview_timer.stop()

    def _draw_d2d_page_preview(self, page, *, required=False):
        if (not required and page not in self._previews
                and self._d2d_surface.info.driver == "hardware"):
            return self._draw_initial_page_without_preview(page)
        self._set_page_transform(self._page_transforms[page])
        width, height = self._page_sizes[page]
        preview = self._page_preview(page)
        if preview.isNull():
            return self._draw_initial_page_without_preview(page)
        bitmap = self._native_bitmap(self._d2d_previews, page, preview)
        self._d2d_surface.draw_bitmap(bitmap, 0, 0, width, height)
        return _CPU_PREVIEW_FRAME

    def _draw_d2d_tiles(self, page, exposed):
        transform = self._page_transforms[page]
        for key, (pixmap, region) in self._tiles.items():
            if key not in self._wanted or key[0] != page:
                continue
            visible = transform.mapRect(region).intersected(exposed)
            if visible.isEmpty():
                continue
            self._set_page_transform(transform)
            tile = self._native_bitmap(self._d2d_tiles, key, pixmap)
            self._d2d_surface.draw_bitmap(
                tile, region.left(), region.top(), region.right(), region.bottom())

    def _paint_d2d(self):
        ratio = max(1.0, self.viewport().devicePixelRatioF())
        size = (self.viewport().size(), ratio)
        if size != self._d2d_size:
            self._d2d_surface.resize(
                round(self.viewport().width() * ratio),
                round(self.viewport().height() * ratio), 96.0 * ratio)
            self._d2d_size = size
        exposed = self._visible_scene_rect()
        started = time.perf_counter()
        self._d2d_surface.begin_frame(reader_background().rgba())
        rasterized = {}
        measured_scenes = []
        night_pages = []
        active_overlays = []
        hardware = self.render_device == "gpu"
        for page, _preview, rect in self.canvas._pages:
            if not rect.intersects(exposed):
                continue
            transform = self._page_transforms[page]
            self._set_page_transform(transform)
            width, height = self._page_sizes[page]
            standby_scene = self._draw_standby_gpu_scene(page)
            vector_scene = standby_scene if standby_scene is not None else self._display_vector_scene(page)
            if vector_scene is not None and vector_scene.supported:
                frame = self._draw_vector_page(page, vector_scene) if standby_scene is None else None
                if frame is _CPU_PREVIEW_FRAME:
                    rasterized[page] = "CPU"
                elif frame is not _WAITING_GPU_FRAME:
                    if frame is not None:
                        measured_scenes.append(frame)
                    rasterized[page] = ("GPU" if CPU_RASTER_SCENE_FEATURES.isdisjoint(vector_scene.features)
                                        else "CPU+GPU")
            else:
                cpu_needed = self._cpu_tiles_needed(page, vector_scene)
                if cpu_needed or self._allow_initial_cpu_preview(page):
                    if self._draw_d2d_page_preview(page, required=cpu_needed) is _CPU_PREVIEW_FRAME:
                        rasterized[page] = "CPU"
                else:
                    self._draw_initial_page_without_preview(page)
                if cpu_needed:
                    self._draw_d2d_tiles(page, exposed)
            if self._document_night_enabled and page in rasterized:
                night_plan = self._night_plan(page, self._page_preview(page))
                if night_plan is not None:
                    mask = self._native_bitmap(self._night_gpu_masks, page, night_plan.mask)
                    night_pages.append((mask, self._retained_page_transform(page), width, height))
            if page == self.canvas._active_page:
                if self._document_night_enabled:
                    active_overlays.append(page)
                else:
                    self._draw_d2d_overlays()
        if night_pages:
            self._d2d_surface.apply_document_night(night_pages)
        # Selection, search and editing overlays retain their ordinary colors.
        for page in active_overlays:
            self._set_page_transform(self._page_transforms[page])
            self._draw_d2d_overlays()
        self._d2d_surface.end_frame()
        if self._zoom_sharp_after_frame and self._zoom_animation_timer.isActive():
            self._zoom_sharp_after_frame = False
            self._sharp_refine_timer.start(0)
        if hardware:
            self._gpu_presented_pages.update(page for page, device in rasterized.items()
                                             if device in ("GPU", "CPU+GPU"))
        if self._gpu_preparation_page is not None:
            self._render_preparation_timer.start()
        if measured_scenes:
            self._record_zoom_vector_frame(measured_scenes, time.perf_counter() - started)
        if self._d2d_tiles:
            # Release CPU tile uploads after the page switches to vector drawing.
            for key in tuple(self._d2d_tiles):
                if rasterized.get(key[0]) in ("GPU", "CPU+GPU"):
                    self._d2d_tiles.pop(key)[1].close()
        self._rasterized_pages = rasterized
        self._suspended_rasterized_pages.clear()
        self._notify_render_device()

    def paintEvent(self, event):
        if self._d2d_requested:
            try:
                self._ensure_d2d()
                if self._d2d_surface is not None:
                    self._paint_d2d()
                    event.accept()
                    self._finish_initial_gpu_frame()
                    return
            except (OSError, RuntimeError, ValueError) as error:
                # A device-loss or native-load failure must never blank the PDF.
                self._backend_failure = str(error)
                self._release_d2d_surface(disable=True)
        super().paintEvent(event)
        self._finish_initial_gpu_frame()

    def _finish_initial_gpu_frame(self):
        self._record_first_page_frame()
        if getattr(self, "_gpu_initial_frame_pending", False):
            self._gpu_initial_frame_pending = False
            # Run on a later event-loop turn, after the completed first paint.
            if self._d2d_requested:
                self._schedule_vector_refine(0)

    def _verify_gpu(self):
        if self._gpu_surface is not None and not self._gpu_surface.isValid():
            # Keep document, image cache, scroll position and interaction state.
            self._gpu_surface = None
            self.setViewport(QWidget())
            self.viewport().setObjectName("documentViewportSurface")
            self.setMouseTracking(True)
            self.canvas.refresh_cursor()
            self.viewport().update()
        self._notify_render_device()

    def render_document(self, document, pages, active_page):
        pages = list(pages)
        changed = document is not self._document
        if changed or active_page != self.canvas._active_page:
            self._gpu_preparation_page = active_page if self._d2d_requested else None
        if self._vector_refine_process is None:
            for page in pages:
                pending = self._prefetch_jobs.get(page)
                if (pending and pending["document"] is document and
                        pending["generation"] == document.render_generation):
                    self._prefetch_jobs.pop(page)
                    self._vector_refine_process = pending["process"]
                    self._vector_refine_job = pending
                    break
        job = self._vector_refine_job
        promote = bool(job and job.get("document") is document and
            job.get("generation") == document.render_generation and job.get("page") in pages)
        self.stop_rendering(keep_vector_refine_worker=promote)
        if promote:
            job["speculative"] = False
            prioritize = getattr(self._vector_refine_process, "promote", None)
            if callable(prioritize):
                prioritize()
        self._begin_page_switch(document, active_page)
        self._gpu_initial_frame_pending = self._d2d_requested
        self._rasterized_pages.clear()
        generation = document.render_generation
        if changed or getattr(self, "_document_generation", None) != generation:
            self._discard_initial_previews()
            self._raster_worker.reset()
            self._raster_previews.clear()
            self._suspended_rasterized_pages.clear()
            self._gpu_presented_pages.clear()
            self._night_display = None
            self._release_night_masks()
            self._vector_refine_attempted.clear()
            self._prefetch_attempted.clear()
            if (self._document is None or
                    os.path.normcase(os.path.abspath(self._document.path)) !=
                    os.path.normcase(os.path.abspath(document.path))):
                self._rotations.clear()
            self._previews.clear()
            for _identity, bitmap in tuple(self._d2d_previews.values()):
                bitmap.close()
            self._d2d_previews.clear()
            self._vector_pages.clear()
            self._vector_viewport_pages.clear()
            self._clear_native_vector_scenes()
            self._clear_tiles()
        self._document = document
        self._document_generation = generation
        self._previews = {p: pix for p, pix in self._previews.items() if p in pages}
        for page in tuple(self._night_gpu_masks):
            if page not in pages:
                self._night_gpu_masks.pop(page)[1].close()
        for page in tuple(self._d2d_previews):
            if page not in pages:
                _identity, bitmap = self._d2d_previews.pop(page)
                bitmap.close()
        self._page_sizes = {p: document.page_size(p) for p in pages}
        self._discard_initial_previews(pages)
        self._trim_nearby_native_pages()
        for page in pages:
            if not self._d2d_hardware_requested:
                self._page_preview(page)
            else:
                self._schedule_initial_preview(page)
        # Document invalidation owns the scene cache. Ask it on every refresh
        # so an edit on the same page cannot leave stale native geometry here.
        self._vector_pages = {
            page: self._gpu_vector_page(document, page) for page in pages
        } if self._d2d_requested else {}
        self.canvas._active_page = active_page
        self._layout_pages()
        self._schedule_refine()
        self._schedule_vector_refine()
        self._notify_render_device()
        self._schedule_page_prefetch()

    def page_rotation(self, page):
        return self._rotations.get(page, 0)

    def displayed_page_size(self, document, page):
        w, h = document.page_size(page)
        return (h, w) if self.page_rotation(page) % 180 else (w, h)

    def rotate_page_view(self, page, degrees):
        """Rotate display geometry only; never mutate the PDF or its history."""
        if self._document is None or page not in self._page_sizes:
            return
        if degrees % 90:
            raise ValueError("View rotation must be a multiple of 90 degrees")
        angle = (self.page_rotation(page) + degrees) % 360
        if angle:
            self._rotations[page] = angle
        else:
            self._rotations.pop(page, None)
        self.stop_rendering()
        self._layout_pages()
        self._schedule_refine()

    def _page_layout(self, zoom):
        layout = {}
        left, height = 0.0, 0.0
        for page, (w, h) in self._page_sizes.items():
            angle = self.page_rotation(page)
            transform = QTransform().translate(left, 0)
            offset = {0: (0, 0), 90: (h, 0), 180: (w, h), 270: (0, w)}[angle]
            transform.translate(offset[0] * zoom, offset[1] * zoom)
            transform.rotate(angle)
            transform.scale(zoom, zoom)
            rect = transform.mapRect(QRectF(0, 0, w, h))
            layout[page] = transform, rect
            left = rect.right() + 16
            height = max(height, rect.height())
        return layout, QRectF(0, 0, max(0, left - 16), height)

    def _layout_pages(self, *, notify=True):
        self._updating = True
        try:
            self.canvas.zoom = self.zoom
            layout, bounds = self._page_layout(self.zoom)
            empty = QPixmap()
            self._page_transforms = {page: matrix for page, (matrix, _rect) in layout.items()}
            self.canvas._pages = [(page, self._previews.get(page, empty), rect)
                                  for page, (_matrix, rect) in layout.items()]
            self.canvas._pix = self.canvas._pages[0][1] if self.canvas._pages else None
            self.setSceneRect(bounds)
        finally:
            self._updating = False
        if notify:
            self.viewport().update()
            self.viewport_changed.emit()

    def _apply_preview_zoom(
            self, zoom, position=None, anchor=_CURRENT_ZOOM_ANCHOR, *, keep_sharp_refine=False):
        if position is None:
            position = self.viewport().rect().center()
        if anchor is _CURRENT_ZOOM_ANCHOR:
            anchor = self.canvas._page_point(self.mapToScene(position))
        # Toolbar zoom can set view.zoom before asking the canvas to relayout.
        # The canvas still describes the frame actually on screen.
        old_zoom = self.canvas.zoom
        self.zoom = max(self.ZOOM_MIN, min(self.ZOOM_MAX, zoom))
        self.stop_rendering(
            keep_zoom_animation=True, keep_vector_refine_worker=True,
            keep_sharp_refine=keep_sharp_refine)
        self._layout_pages(notify=False)
        if anchor is not None:
            page, point = anchor
            for index, _pix, rect in self.canvas._pages:
                if index == page:
                    target = self._page_transforms[page].map(point)
                    actual = self.mapToScene(position)
                    self._updating = True
                    try:
                        self.horizontalScrollBar().setValue(
                            self.horizontalScrollBar().value() + round(target.x() - actual.x()))
                        self.verticalScrollBar().setValue(
                            self.verticalScrollBar().value() + round(target.y() - actual.y()))
                    finally:
                        self._updating = False
                    break
        self._schedule_refine(90)
        if keep_sharp_refine and not self._zoom_animation_timer.isActive():
            self._settle_zoom_sharp()
        if not self._zoom_animation_timer.isActive() and self.zoom != old_zoom:
            self._schedule_vector_refine(0)
        self.viewport().update()
        self.viewport_changed.emit()
        if self.zoom != old_zoom:
            self.zoom_changed.emit(self.zoom)
        self._schedule_page_prefetch()

    def preview_zoom(self, zoom, position=None):
        self._zoom_animation_timer.stop()
        self._zoom_animation_target = max(
            self.ZOOM_MIN, min(self.ZOOM_MAX, zoom))
        self._apply_preview_zoom(self._zoom_animation_target, position)

    def _start_zoom_animation(self, zoom, position=None):
        target = max(self.ZOOM_MIN, min(self.ZOOM_MAX, zoom))
        animating = self._zoom_animation_timer.isActive()
        if animating and target == self._zoom_animation_target:
            return
        if target == self.zoom:
            if animating:
                self._cancel_sharp_refine()
            self._zoom_animation_timer.stop()
            return
        self._cancel_sharp_refine()
        if position is None:
            position = self.viewport().rect().center()
        self._zoom_animation_start = self.zoom
        self._zoom_animation_target = target
        self._zoom_animation_position = position
        self._zoom_animation_anchor = self.canvas._page_point(
            self.mapToScene(position))
        self._zoom_animation_started = time.monotonic()
        self._zoom_animation_timer.start(0)
        self._zoom_sharp_after_frame = (self._d2d_surface is not None
                                       and self._zoom_animation_anchor is not None)

    def _animate_zoom_step(self):
        elapsed = max(0.0, time.monotonic() - self._zoom_animation_started)
        progress = min(1.0, elapsed / ZOOM_ANIMATION_DURATION_SECONDS)
        eased = 1.0 - (1.0 - progress) ** 3
        zoom = (self._zoom_animation_target if progress >= 1.0 else
                self._zoom_animation_start +
                (self._zoom_animation_target - self._zoom_animation_start) * eased)
        if progress < 1.0:
            period = ZOOM_ANIMATION_FRAME_MS / 1000
            until_next = min(period - elapsed % period,
                             ZOOM_ANIMATION_DURATION_SECONDS - elapsed)
            self._zoom_animation_timer.start(max(1, math.ceil(until_next * 1000)))
        self._apply_preview_zoom(
            zoom, self._zoom_animation_position, self._zoom_animation_anchor,
            keep_sharp_refine=True)

    def _prepare_zoom_sharp(self):
        anchor = self._zoom_animation_anchor
        if anchor is None or self._zoom_sharp_request is not None or self._d2d_size is None:
            return
        page, point = anchor
        cached = self._d2d_vector_paths.get(page)
        if cached is None or page not in self._page_sizes:
            return
        scene, draws, _resources, retained = cached
        if (scene is None or not scene.supported or scene.viewport is not None
                or retained is None or retained.closed or len(draws) < 256):
            return
        zoom = self._zoom_animation_target
        small, adaptive = self._zoom_vector_limits(scene)
        if small or (adaptive and self._has_zoom_vector_headroom(retained, zoom)):
            return  # This scene can draw exact vectors on each animation frame.
        if "image-downsample" in scene.features and scene.raster_scale < self._vector_raster_scale(zoom):
            return  # Wait for the existing higher-density image preparation path.

        layout, bounds = self._page_layout(zoom)
        size, _ratio = self._d2d_size
        matrix, _rect = layout[page]
        target = matrix.map(point)
        cursor = self._zoom_animation_position

        def origin(extent, viewport, position):
            if extent <= viewport:
                return (viewport - round(extent)) // 2
            return -max(0, min(round(extent) - viewport, round(position)))

        offset = QPointF(origin(bounds.width(), size.width(), target.x() - cursor.x()),
                         origin(bounds.height(), size.height(), target.y() - cursor.y()))
        key = (retained, self._native_page_transform(matrix, offset), self._d2d_size)
        if self._request_sharp(page, key):
            self._zoom_sharp_request = (page, key)

    def _settle_zoom_sharp(self):
        self._zoom_sharp_after_frame = False
        if self._zoom_sharp_request is None:
            return
        page, (retained, predicted, expected_surface) = self._zoom_sharp_request
        self._zoom_sharp_request = None
        cached = self._d2d_vector_paths.get(page)
        if cached is not None and cached[3] is retained and page in self._page_transforms:
            actual = self._retained_page_transform(page)
            viewport = self.viewport()
            actual_surface = (viewport.size(), max(1.0, viewport.devicePixelRatioF()))
            # Qt rounds scroll positions to whole pixels on each animation step.
            if (actual_surface == expected_surface
                    and actual[:4] == predicted[:4]
                    and abs(actual[4] - predicted[4]) <= 2
                    and abs(actual[5] - predicted[5]) <= 2):
                key = (retained, actual, actual_surface)
                self._sharp_attempted[page] = key
                if self._sharp_pending_key is not None:
                    self._sharp_pending_key = (page, key)
                    self._sharp_poll_timer.start()
                return
        self._cancel_sharp_refine()

    def _cancel_sharp_refine(self):
        self._sharp_refine_timer.stop()
        self._sharp_poll_timer.stop()
        self._sharp_pending_key = None
        self._zoom_sharp_request = None
        self._zoom_sharp_after_frame = False
        self._sharp_attempted.clear()
        if self._d2d_surface is not None:
            cancel = getattr(self._d2d_surface, "cancel_sharp", None)
            if cancel is not None:
                cancel()

    def _schedule_visible_sharp_refine(self):
        if (not self._sharp_poll_timer.isActive() or
                self._d2d_surface.sharp_margin_pending() is True):
            self._sharp_refine_timer.start(0)

    def _start_sharp_refine(self):
        self._sharp_refine_timer.stop()
        if self._d2d_surface is None or self._document is None or \
                not self.isVisible():
            return
        if self._zoom_animation_timer.isActive():
            self._prepare_zoom_sharp()
            return
        if self._sharp_poll_timer.isActive() and self._d2d_surface.sharp_margin_pending() is not True:
            return
        exposed = self._visible_scene_rect()
        visible = {page for page, _preview, rect in self.canvas._pages if rect.intersects(exposed)}
        self._sharp_attempted = {p: key for p, key in self._sharp_attempted.items() if p in visible}
        for page in sorted(visible):
            cached = self._d2d_vector_paths.get(page)
            if cached is None or cached[3] is None:
                continue
            scene = cached[0]
            if scene is not None and (
                    (scene.viewport is not None and not self._viewport_scene_covers(page, scene))
                    or self._image_refinement_pending(page, scene)):
                continue
            transform = self._retained_page_transform(page)
            retained = cached[3]
            key = (retained, transform, self._d2d_size)
            if self._sharp_attempted.get(page) == key:
                continue
            if (self._sharp_poll_timer.isActive() and
                    self._d2d_surface.draw_sharp_scene(retained, transform)):
                continue
            if self._request_sharp(page, key):
                return

    def _request_sharp(self, page, key):
        self._sharp_attempted[page] = key
        retained, transform, _size = key
        try:
            pending = self._d2d_surface.request_sharp_scene(retained, transform)
        except (OSError, RuntimeError, ValueError):
            pending = False
        if pending:
            self._sharp_pending_key = (page, key)
            # The import copies GPU tiles onto the display context. A zoom
            # target leaves them on the worker until the animation settles.
            if not self._zoom_animation_timer.isActive():
                self._sharp_poll_timer.start()
        else:
            self.viewport().update()
        return pending

    def _poll_sharp_refine(self):
        if self._d2d_surface is None:
            self._sharp_poll_timer.stop()
            return
        try:
            status = self._d2d_surface.sharp_status()
        except (OSError, RuntimeError, ValueError):
            status = 0
        if status in (1, 3):
            if status == 3:
                self.viewport().update()
            return
        self._sharp_poll_timer.stop()
        if status == 2 and self._sharp_pending_key is not None:
            self._sharp_attempted.pop(self._sharp_pending_key[0], None)
        self._sharp_pending_key = None
        self.viewport().update()
        self._sharp_refine_timer.start(0)

    def _update_render_preparation(self):
        preparing = False
        page = self._gpu_preparation_page
        if page is not None and self._d2d_requested and self._document is not None:
            scene = self._display_vector_scene(page)
            if scene is not None and scene.supported:
                waiting = (self._d2d_hardware_requested and page not in self._gpu_presented_pages
                           and (self._d2d_surface is None or self.render_device == "gpu"))
                preparing = waiting and self.isVisible()
                if not waiting:
                    self._gpu_preparation_page = None
            elif scene is None or scene.reason not in GPU_PENDING_SCENE_REASONS:
                self._gpu_preparation_page = None
            elif self.isVisible():
                # While preparation is queued or running, the reader uses only
                # its initial preview. Subsequent refinement has no status text.
                preparing = not self._cpu_tiles_needed(page, scene)
        else:
            self._gpu_preparation_page = None
        if self._render_preparing != preparing:
            self._render_preparing = preparing
            self.render_preparation_changed.emit(preparing)

    def _visible_scene_rect(self):
        return self.mapToScene(self.viewport().rect()).boundingRect()

    def _schedule_refine(self, delay=40):
        self._tile_timer.stop()
        self._pending.clear()
        if self._document is not None and self.isVisible():
            self._refine_timer.start(delay)

    def _viewport_moved(self, *_args):
        if self._updating:
            return
        if self._d2d_requested and self._d2d_vector_paths:
            self._gpu_pan_idle_timer.start()
        pending = self._sharp_pending_key
        keep = False
        if pending is not None:
            page, (retained, previous, size) = pending
            cached = self._d2d_vector_paths.get(page)
            if cached is not None and cached[3] is retained and page in self._page_transforms:
                current = self._retained_page_transform(page)
                # A translated viewport can display the job's completed tiles
                # immediately. Let useful work finish instead of starving it
                # with every wheel event; distant moves still cancel promptly.
                keep = (size == self._d2d_size and current[:4] == previous[:4] and
                        abs(current[4] - previous[4]) < self.viewport().width() and
                        abs(current[5] - previous[5]) < self.viewport().height() and
                        any(p == page and rect.intersects(self._visible_scene_rect())
                            for p, _preview, rect in self.canvas._pages))
        if not keep:
            self._cancel_sharp_refine()
        self._pause_page_prefetch()
        self.viewport().update()
        self.viewport_changed.emit()
        self._schedule_refine()
        if self._vector_raster_scale() >= 4:
            self._schedule_vector_refine()

    def _cpu_tiles_needed(self, page, scene):
        if not self._d2d_requested or scene is None:
            return True
        if scene.supported:
            return False
        if scene.reason not in GPU_PENDING_SCENE_REASONS:
            return True
        if (getattr(self, "_gpu_initial_frame_pending", False) or page in self._vector_refine_pages
                or self._zoom_animation_timer.isActive()):
            return False
        job = self._vector_refine_job
        return not (job and not job.get("speculative") and job["page"] == page
                    and job["document"] is self._document
                    and job["generation"] == self._document.render_generation)

    def _plan_tiles(self):
        self._pending.clear()
        self._wanted.clear()
        if self._document is None or not self.isVisible():
            return
        exposed = self._visible_scene_rect()
        # Keep small text smooth at fit-page zoom without letting HiDPI or
        # oversized windows create unbounded raster requests.
        supersample = min(2.0, 2.0 / max(1.0, self.zoom))
        ratio = min(max(supersample, self.viewport().devicePixelRatioF()),
                    math.sqrt(VIEWPORT_PIXELS / max(1, exposed.width() * exposed.height())))
        scale = round(self.zoom * ratio, 6)
        requests = []
        for page, _pixmap, rect in self.canvas._pages:
            visible = rect.intersected(exposed)
            if visible.isEmpty():
                continue
            vector_scene = self._display_vector_scene(page)
            if not self._cpu_tiles_needed(page, vector_scene):
                continue
            inverse, _valid = self._page_transforms[page].inverted()
            region = inverse.mapRect(visible)
            local = QRectF(region.x() * scale, region.y() * scale,
                           region.width() * scale, region.height() * scale)
            for y in range(max(0, math.floor(local.top() / TILE_PIXELS)),
                           math.ceil(local.bottom() / TILE_PIXELS)):
                for x in range(max(0, math.floor(local.left() / TILE_PIXELS)),
                               math.ceil(local.right() / TILE_PIXELS)):
                    key = (page, scale, x, y)
                    distance = ((x + 0.5) * TILE_PIXELS - local.center().x()) ** 2 + \
                               ((y + 0.5) * TILE_PIXELS - local.center().y()) ** 2
                    requests.append((distance, key))
        for _distance, key in sorted(requests)[:MAX_VISIBLE_TILES]:
            self._wanted.add(key)
            if key in self._tiles:
                self._tiles.move_to_end(key)
            else:
                self._pending.append(key)
        if self._pending:
            self._tile_timer.start(0)
        self.viewport().update()

    def _render_next_tile(self):
        if self._document is None or not self.isVisible() or self._raster_worker.request is not None:
            return
        generation = self._document.render_generation
        while self._raster_previews:
            page = next(iter(self._raster_previews))
            scale = self._raster_previews.pop(page)
            if page in self._page_sizes and page not in self._previews:
                token = ("preview", generation, page)
                self._raster_worker.submit(self._document, token, page, scale, None)
                return
        if not self._pending:
            return
        key = self._pending.pop(0)
        page, scale, x, y = key
        if (key in self._tiles or page not in self._page_sizes
                or not self._cpu_tiles_needed(page, self._display_vector_scene(page))):
            if self._pending:
                self._tile_timer.start(1)
            return
        # One-pixel overlap prevents hairline gaps from rounded clip boundaries.
        clip = ((x * TILE_PIXELS - 1) / scale, (y * TILE_PIXELS - 1) / scale,
                ((x + 1) * TILE_PIXELS + 1) / scale,
                ((y + 1) * TILE_PIXELS + 1) / scale)
        token = ("tile", generation, key)
        self._raster_worker.submit(self._document, token, page, scale, clip)

    def _accept_raster_result(self, token, pixels, error):
        kind, generation, target = token
        if self._document is None or generation != self._document.render_generation:
            return
        if error is not None:
            self._pending.clear()
            self._raster_previews.clear()
            self.render_failed.emit(error)
            return
        px, py, w, h, stride, samples = pixels
        if kind == "preview":
            if target in self._page_sizes and target not in self._previews:
                self._previews[target] = QPixmap.fromImage(qimage_from_render(w, h, stride, samples))
                self.viewport().update()
        elif target in self._wanted:
            self._install_raster_tile(target, px, py, w, h, stride, samples)
        if self._raster_previews or self._pending:
            self._tile_timer.start(0)

    def _install_raster_tile(self, key, px, py, w, h, stride, samples):
        scale = key[1]
        pixmap = QPixmap.fromImage(qimage_from_render(w, h, stride, samples))
        tile = (pixmap, QRectF(px / scale, py / scale, w / scale, h / scale))
        cost = pixmap.width() * pixmap.height() * 4
        while self._tiles and self._tile_bytes + cost > TILE_CACHE_BYTES:
            old_key, (old_pixmap, _rect) = self._tiles.popitem(last=False)
            self._tile_bytes -= old_pixmap.width() * old_pixmap.height() * 4
            native = self._d2d_tiles.pop(old_key, None)
            if native is not None:
                native[1].close()
        self._tiles[key] = tile
        self._tile_bytes += cost
        self.viewport().update()

    def drawBackground(self, painter, exposed):
        painter.fillRect(exposed, reader_background())
        painter.setRenderHint(QPainter.SmoothPixmapTransform)
        for page, _preview, rect in self.canvas._pages:
            if not rect.intersects(exposed):
                continue
            transform = self._page_transforms[page]
            w, h = self._page_sizes[page]
            preview = self._page_preview(page)
            night_plan = self._night_plan(page, preview)
            page_rect = QRectF(0, 0, w, h)
            painter.save()
            painter.setTransform(transform, True)
            painter.setClipRect(page_rect, Qt.IntersectClip)
            display_preview = (self._night_display.pixmap(preview, (0, 0, w, h), night_plan)
                               if night_plan is not None else preview)
            painter.fillRect(page_rect, Qt.white)
            if not display_preview.isNull():
                painter.drawPixmap(page_rect, display_preview, QRectF(display_preview.rect()))
            for key, (pixmap, region) in self._tiles.items():
                if key not in self._wanted or key[0] != page:
                    continue
                if transform.mapRect(region).intersects(exposed):
                    display_tile = (self._night_display.pixmap(pixmap,
                        (region.left(), region.top(), region.right(), region.bottom()), night_plan)
                        if night_plan is not None else pixmap)
                    painter.drawPixmap(region, display_tile, QRectF(display_tile.rect()))
            if page == self.canvas._active_page:
                self.canvas.paint_overlays(painter, zoom=1, origin=QPointF())
                controller = getattr(self, "object_controller", None)
                if controller is not None:
                    controller.paint(painter)
            painter.restore()

    def _clear_tiles(self):
        self._tiles.clear()
        for _identity, bitmap in tuple(self._d2d_tiles.values()):
            bitmap.close()
        self._d2d_tiles.clear()
        self._tile_bytes = 0
        self._wanted.clear()

    def stop_rendering(self, *, keep_zoom_animation=False,
                       keep_vector_refine_worker=False, keep_sharp_refine=False):
        if not keep_sharp_refine:
            self._cancel_sharp_refine()
        self._gpu_pan_idle_timer.stop()
        self._page_switch_started = None
        self._prefetch_timer.stop()
        self._gpu_initial_frame_pending = False
        self._refine_timer.stop()
        self._tile_timer.stop()
        self._vector_refine_timer.stop()
        self._stop_prefetch_workers()
        if not keep_vector_refine_worker:
            self._stop_vector_refine_worker()
        if not keep_zoom_animation:
            self._zoom_animation_timer.stop()
        self._pending.clear()
        self._vector_refine_pages.clear()
        self._render_preparation_timer.start()

    def clear(self):
        self.stop_rendering()
        self._discard_initial_previews()
        self._raster_worker.reset()
        self._raster_previews.clear()
        self._night_display = None
        self._release_night_masks()
        self._prefetch_ready.clear()
        self._prefetch_failures.clear()
        self._document = None
        self._gpu_preparation_page = None
        self._suspended_rasterized_pages.clear()
        self._gpu_presented_pages.clear()
        self._previews.clear()
        for _identity, bitmap in tuple(self._d2d_previews.values()):
            bitmap.close()
        self._d2d_previews.clear()
        self._clear_native_vector_scenes()
        self._page_sizes.clear()
        self._page_transforms.clear()
        self._rotations.clear()
        self._vector_pages.clear()
        self._vector_viewport_pages.clear()
        self._clear_tiles()
        self.canvas.clear()
        self.setSceneRect(QRectF())
        self.viewport_changed.emit()

    def set_interaction_mode(self, mode):
        self.canvas.set_interaction_mode(mode)

    @contextmanager
    def _batch_scroll(self):
        horizontal, vertical = self.horizontalScrollBar(), self.verticalScrollBar()
        previous = horizontal.value(), vertical.value()
        updating = self._updating
        self._updating = True
        try:
            yield
        finally:
            self._updating = updating
            if not updating and previous != (horizontal.value(), vertical.value()):
                self._viewport_moved()

    def _set_pan_position(self, x, y):
        with self._batch_scroll():
            self.horizontalScrollBar().setValue(x)
            self.verticalScrollBar().setValue(y)

    def _pan_canvas(self, delta):
        self._set_pan_position(self.horizontalScrollBar().value() - delta.x(),
                               self.verticalScrollBar().value() - delta.y())

    def visible_page_rect(self):
        page = self.canvas.active_page_rect()
        visible = page.intersected(self._visible_scene_rect())
        if page.isEmpty() or visible.isEmpty() or visible == page:
            return None
        return QRectF((visible.x() - page.x()) / page.width(),
                      (visible.y() - page.y()) / page.height(),
                      visible.width() / page.width(), visible.height() / page.height())

    def center_on_page_fraction(self, point):
        page = self.canvas.active_page_rect()
        if not page.isEmpty():
            with self._batch_scroll():
                self.centerOn(page.left() + max(0, min(1, point.x())) * page.width(),
                              page.top() + max(0, min(1, point.y())) * page.height())

    def ensure_rect_visible(self, rect):
        transform = self._page_transforms.get(self.canvas._active_page)
        if transform is not None:
            self.ensureVisible(transform.mapRect(rect), 40, 40)

    def center_on_document_point(self, point):
        transform = self._page_transforms.get(self.canvas._active_page)
        if transform is not None:
            self.centerOn(transform.map(point))

    def _forward_mouse(self, name, event):
        controller = getattr(self, "object_controller", None)
        pan_event = (self.canvas.is_panning or event.button() == Qt.MiddleButton
                     or bool(event.buttons() & Qt.MiddleButton))
        if (controller is not None and name in ("mousePressEvent", "mouseDoubleClickEvent")
                and event.button() == Qt.MiddleButton and controller.drag):
            controller.cancel()
            controller.refresh()
        if controller is not None and not pan_event and controller.mouse(name, event):
            event.accept()
            return
        point = self.mapToScene(event.pos())
        proxy = QMouseEvent(event.type(), point, QPointF(event.globalPos()),
                            event.button(), event.buttons(), event.modifiers())
        getattr(self.canvas, name)(proxy)
        event.accept()

    def mousePressEvent(self, event):
        self._forward_mouse("mousePressEvent", event)

    def mouseMoveEvent(self, event):
        self._forward_mouse("mouseMoveEvent", event)

    def mouseReleaseEvent(self, event):
        self._forward_mouse("mouseReleaseEvent", event)

    def mouseDoubleClickEvent(self, event):
        self._forward_mouse("mouseDoubleClickEvent", event)

    def keyPressEvent(self, event):
        controller = getattr(self, "object_controller", None)
        if controller is not None and controller.key(event):
            event.accept()
            return
        super().keyPressEvent(event)

    def keyReleaseEvent(self, event):
        controller = getattr(self, "object_controller", None)
        if controller is not None and controller.key(event, release=True):
            event.accept()
            return
        super().keyReleaseEvent(event)

    def focusOutEvent(self, event):
        self.canvas.cancel_pan()
        controller = getattr(self, "object_controller", None)
        if controller is not None:
            controller.restore_hand()
            if controller.drag:
                controller.cancel()
                controller.refresh()
        super().focusOutEvent(event)

    def leaveEvent(self, event):
        controller = getattr(self, "object_controller", None)
        if controller is not None:
            controller.hovered = None
            if not self.canvas.is_panning:
                self.viewport().unsetCursor()
            self.viewport().update()
        super().leaveEvent(event)

    def contextMenuEvent(self, event):
        point = self.canvas._activate_at(self.mapToScene(event.pos()))
        if point is not None:
            self.canvas.context_requested.emit(point, event.globalPos())
        event.accept()

    def wheelEvent(self, event):
        delta = event.angleDelta().y()
        if not event.modifiers() & (Qt.ControlModifier | Qt.AltModifier):
            if (wheel_scroll_delta(event).x() or not delta) and pan_wheel_event(
                    self, event, set_position=self._set_pan_position):
                self._flip_accum = 0
                return
        if not delta:
            super().wheelEvent(event)
            return
        if event.modifiers() & (Qt.ControlModifier | Qt.AltModifier):
            base = (self._zoom_animation_target
                    if self._zoom_animation_timer.isActive() else self.zoom)
            zoom = (base * (1.25 if delta > 0 else 0.8)
                    if event.modifiers() & Qt.ControlModifier else
                    round(base + (0.01 if delta > 0 else -0.01), 2))
            self._start_zoom_animation(zoom, event.pos())
            event.accept()
            return
        bar = self.verticalScrollBar()
        if (delta < 0 and bar.value() >= bar.maximum()) or \
                (delta > 0 and bar.value() <= bar.minimum()):
            self._flip_accum += delta
            if abs(self._flip_accum) >= self.FLIP_THRESHOLD:
                direction = 1 if self._flip_accum < 0 else -1
                self._flip_accum = 0
                self.page_flip.emit(direction)
            event.accept()
        else:
            self._flip_accum = 0
            if not pan_wheel_event(self, event, set_position=self._set_pan_position):
                super().wheelEvent(event)

    def reset_flip(self):
        self._flip_accum = 0

    def showEvent(self, event):
        super().showEvent(event)
        QTimer.singleShot(0, self._verify_gpu)
        if self._d2d_requested:
            QTimer.singleShot(0, self.viewport().update)
        self._schedule_refine()
        self._schedule_vector_refine()
        self._schedule_page_prefetch()
        if self._d2d_hardware_requested:
            for page in self._page_sizes:
                self._schedule_initial_preview(page)

    def hideEvent(self, event):
        self.canvas.cancel_pan()
        self.stop_rendering()
        self._discard_initial_previews()
        self._raster_worker.reset()
        self._raster_previews.clear()
        if self._d2d_surface is not None and self.render_device == "gpu":
            # The tab still describes its last frame while the surface is gone.
            self._suspended_rasterized_pages.update(self._rasterized_pages)
        self._release_d2d_surface()
        super().hideEvent(event)

    def refresh_display_density(self):
        # A native child surface can retain its old physical dimensions after
        # Qt changes the top-level backing store. Recreate only native resources;
        # document scenes, page coordinates and the exact zoom stay unchanged.
        self._release_d2d_surface()
        self.viewport().updateGeometry()
        self.viewport().update()
        self._schedule_refine()
        self._schedule_vector_refine()

    def resizeEvent(self, event):
        super().resizeEvent(event)
        if hasattr(self, "canvas"):
            self._viewport_moved()


# ReaderPageView remains as the compatibility name used by embedded consumers
# and existing tests. Standalone reader and editor workspaces share the class,
# but each process owns its own document, timers, cache and GPU context.
TiledPageView = ReaderPageView
