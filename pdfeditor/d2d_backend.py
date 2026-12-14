"""Optional Windows Direct2D backend probe.

The native module is isolated from document and Qt state. Loading or probing it
must never be required for the existing CPU/OpenGL display path.
"""

import ctypes
from functools import lru_cache
from ctypes import (CDLL, POINTER, Structure, byref, c_double, c_float, c_int32,
                    c_size_t, c_uint32, c_uint64, c_ubyte, c_void_p, c_wchar)
from dataclasses import dataclass
import os
from pathlib import Path
import sys
from threading import Thread

from . import dev_trace


ABI_VERSION = 28
DRIVER_NAMES = {0: "none", 1: "hardware", 2: "warp"}
_collect_frame_timings = False
_frame_timings = {}


@lru_cache(maxsize=1)
def start_direct_storage_probe():
    """Probe the optional runtime at standalone startup, before opening any file."""
    if (sys.platform != "win32" or os.environ.get("LEAFLET_DIRECT_STORAGE") == "0"
            or os.environ.get("LEAFLET_DX12_TILES") == "0"):
        return
    from .paths import is_frozen, resource
    directory = ("native",) if is_frozen() else ("native", "bin")
    path = resource(*directory, "leaflet_dx12_experiment.dll")
    if not os.path.isfile(path):
        return

    def probe():
        try:
            library = CDLL(path, winmode=0x1100)  # DLL directory and System32.
            check = library.leaflet_dx12_probe_direct_storage
            check.argtypes = []
            check.restype = c_int32
            supported = bool(check())
            if os.environ.get("LEAFLET_DIRECT_STORAGE_TRACE") == "1":
                print(f"Leaflet DirectStorage: {'available' if supported else 'unavailable'}", file=sys.stderr)
        except (OSError, AttributeError):
            pass

    try:
        Thread(target=probe, name="Leaflet DirectStorage probe", daemon=True).start()
    except RuntimeError:
        pass


def set_frame_timing_enabled(enabled):
    global _collect_frame_timings
    _collect_frame_timings = bool(enabled)


def frame_timing_stats():
    return _frame_timings.copy()


def reset_frame_timings():
    _frame_timings.clear()


class _NativeInfo(Structure):
    _fields_ = [
        ("struct_size", c_uint32),
        ("abi_version", c_uint32),
        ("driver", c_uint32),
        ("feature_level", c_uint32),
        ("last_hresult", c_int32),
        ("adapter_name", c_wchar * 128),
    ]


class _PathCommand(Structure):
    _fields_ = [("type", c_uint32), ("points", c_float * 6)]


try:
    from ._path_packer import COMMAND_BYTES, pack_path as _rust_pack_path
except ImportError:
    _rust_pack_path = None
else:
    # The renderer ABI is little-endian, with six float32 coordinate slots.
    if COMMAND_BYTES != ctypes.sizeof(_PathCommand) or sys.byteorder != "little":
        _rust_pack_path = None


def _python_path_array(commands):
    kinds = {"move": 1, "line": 2, "cubic": 3, "close": 4}
    expected = {"move": 2, "line": 2, "cubic": 6, "close": 0}
    native_commands = []
    for command in commands:
        kind, values = command[0], command[1:]
        if kind not in kinds or len(values) != expected.get(kind):
            raise ValueError("invalid Direct2D path command")
        item = _PathCommand()
        item.type = kinds[kind]
        for index, value in enumerate(values):
            item.points[index] = float(value)
        native_commands.append(item)
    if not native_commands:
        raise ValueError("Direct2D path cannot be empty")
    return (_PathCommand * len(native_commands))(*native_commands)


def _path_array(commands):
    from .scene_transfer import PackedCommands
    if isinstance(commands, PackedCommands):
        try:
            from ._path_packer import pack_wire_path
        except ImportError:
            return _python_path_array(commands)
        buffer = pack_wire_path(commands.data)
        if len(buffer) != len(commands) * ctypes.sizeof(_PathCommand):
            raise ValueError("packed path count mismatch")
        return (_PathCommand * len(commands)).from_buffer(buffer)
    if _rust_pack_path is not None and isinstance(commands, tuple):
        try:
            buffer = _rust_pack_path(commands)
        except TypeError:
            # Preserve the legacy API for lists and float-convertible objects.
            return _python_path_array(commands)
        # from_buffer owns a reference to the bytearray until the synchronous
        # renderer call returns; it does not copy the packed coordinate data.
        return (_PathCommand * len(commands)).from_buffer(buffer)
    return _python_path_array(commands)


class _Transform(Structure):
    _fields_ = [
        ("m11", c_float), ("m12", c_float),
        ("m21", c_float), ("m22", c_float),
        ("dx", c_float), ("dy", c_float),
    ]


class _GradientStop(Structure):
    _fields_ = [("position", c_float), ("argb", c_uint32)]


class _NightPage(Structure):
    _fields_ = [('mask', c_void_p), ('transform', _Transform), ('width', c_float), ('height', c_float)]


class _SceneCommand(Structure):
    _fields_ = [
        ("type", c_uint32), ("flags", c_uint32),
        ("resource", c_void_p), ("stroke_style", c_void_p),
        ("transform", _Transform), ("values", c_float * 8),
        ("uint_values", c_uint32 * 4), ("data", c_void_p),
        ("data_count", c_uint32),
    ]


@dataclass(frozen=True)
class D2DBackendInfo:
    available: bool
    driver: str = "none"
    feature_level: int = 0
    adapter_name: str = ""
    hresult: int = 0
    reason: str = ""


def _library_path():
    if getattr(sys, "frozen", False):
        base = Path(getattr(sys, "_MEIPASS", Path(sys.executable).parent))
        return base / "native" / "spdf_d2d_renderer.dll"
    return Path(__file__).resolve().parents[1] / "native" / "bin" / \
        "spdf_d2d_renderer.dll"


def _load_library(path):
    library = CDLL(str(path))
    library.spdf_d2d_abi_version.argtypes = []
    library.spdf_d2d_abi_version.restype = c_uint32
    if library.spdf_d2d_abi_version() != ABI_VERSION:
        raise OSError("native renderer ABI mismatch")
    library.spdf_d2d_probe.argtypes = [POINTER(_NativeInfo)]
    library.spdf_d2d_probe.restype = c_int32
    library.spdf_d2d_create_surface.argtypes = [
        c_size_t, c_uint32, c_uint32, c_float, POINTER(_NativeInfo),
        POINTER(c_void_p)]
    library.spdf_d2d_create_surface.restype = c_int32
    library.spdf_d2d_resize_surface.argtypes = [
        c_void_p, c_uint32, c_uint32, c_float]
    library.spdf_d2d_resize_surface.restype = c_int32
    library.spdf_d2d_clear_surface.argtypes = [c_void_p, c_uint32]
    library.spdf_d2d_clear_surface.restype = c_int32
    library.spdf_d2d_begin_frame.argtypes = [c_void_p, c_uint32]
    library.spdf_d2d_begin_frame.restype = c_int32
    library.spdf_d2d_set_transform.argtypes = [
        c_void_p, c_float, c_float, c_float, c_float, c_float, c_float]
    library.spdf_d2d_set_transform.restype = c_int32
    library.spdf_d2d_create_bitmap.argtypes = [
        c_void_p, c_void_p, c_uint32, c_uint32, c_uint32, POINTER(c_void_p)]
    library.spdf_d2d_create_bitmap.restype = c_int32
    library.spdf_d2d_create_path.argtypes = [
        c_void_p, POINTER(_PathCommand), c_uint32, c_uint32, POINTER(c_void_p)]
    library.spdf_d2d_create_path.restype = c_int32
    library.spdf_d2d_create_geometry_group.argtypes = [
        c_void_p, POINTER(c_void_p), POINTER(_Transform), c_uint32,
        c_uint32, POINTER(c_void_p)]
    library.spdf_d2d_create_geometry_group.restype = c_int32
    library.spdf_d2d_create_stroke_style.argtypes = [
        c_void_p, c_uint32, c_uint32, c_uint32, c_uint32, c_float, c_float,
        POINTER(c_float), c_uint32, POINTER(c_void_p)]
    library.spdf_d2d_create_stroke_style.restype = c_int32
    library.spdf_d2d_create_stroked_path.argtypes = [
        c_void_p, c_void_p, c_float, c_void_p, POINTER(c_void_p)]
    library.spdf_d2d_create_stroked_path.restype = c_int32
    library.spdf_d2d_push_clip_path.argtypes = [c_void_p, c_void_p]
    library.spdf_d2d_push_clip_path.restype = c_int32
    library.spdf_d2d_pop_clip.argtypes = [c_void_p]
    library.spdf_d2d_pop_clip.restype = c_int32
    library.spdf_d2d_push_opacity_layer.argtypes = [c_void_p, c_float]
    library.spdf_d2d_push_opacity_layer.restype = c_int32
    library.spdf_d2d_pop_layer.argtypes = [c_void_p]
    library.spdf_d2d_pop_layer.restype = c_int32
    library.spdf_d2d_begin_mask.argtypes = [
        c_void_p, c_float, c_float, c_float, c_float, c_uint32, c_uint32]
    library.spdf_d2d_begin_mask.restype = c_int32
    library.spdf_d2d_end_mask.argtypes = [
        c_void_p, POINTER(c_float), c_uint32]
    library.spdf_d2d_end_mask.restype = c_int32
    library.spdf_d2d_begin_composite_group.argtypes = [
        c_void_p, c_uint32, c_float, c_uint32]
    library.spdf_d2d_begin_composite_group.restype = c_int32
    library.spdf_d2d_end_composite_group.argtypes = [c_void_p]
    library.spdf_d2d_end_composite_group.restype = c_int32
    library.spdf_d2d_begin_clip_group.argtypes = [c_void_p, c_void_p]
    library.spdf_d2d_begin_clip_group.restype = c_int32
    library.spdf_d2d_end_clip_group.argtypes = [c_void_p]
    library.spdf_d2d_end_clip_group.restype = c_int32
    library.spdf_d2d_begin_composite_mask.argtypes = [
        c_void_p, c_float, c_float, c_float, c_float, c_uint32, c_uint32]
    library.spdf_d2d_begin_composite_mask.restype = c_int32
    library.spdf_d2d_end_composite_mask.argtypes = [
        c_void_p, POINTER(c_float), c_uint32]
    library.spdf_d2d_end_composite_mask.restype = c_int32
    library.spdf_d2d_set_luminosity_lut.argtypes = [c_void_p, POINTER(c_ubyte), c_uint32, c_uint32]
    library.spdf_d2d_set_luminosity_lut.restype = c_int32
    library.spdf_d2d_read_pixels.argtypes = [c_void_p, c_void_p, c_size_t]
    library.spdf_d2d_read_pixels.restype = c_int32
    library.spdf_d2d_draw_bitmap.argtypes = [
        c_void_p, c_void_p, c_float, c_float, c_float, c_float, c_float, c_uint32]
    library.spdf_d2d_draw_bitmap.restype = c_int32
    library.spdf_d2d_fill_rect.argtypes = [
        c_void_p, c_float, c_float, c_float, c_float, c_uint32]
    library.spdf_d2d_fill_rect.restype = c_int32
    library.spdf_d2d_stroke_rect.argtypes = [
        c_void_p, c_float, c_float, c_float, c_float, c_uint32, c_float]
    library.spdf_d2d_stroke_rect.restype = c_int32
    library.spdf_d2d_fill_path.argtypes = [c_void_p, c_void_p, c_uint32]
    library.spdf_d2d_fill_path.restype = c_int32
    library.spdf_d2d_stroke_path.argtypes = [
        c_void_p, c_void_p, c_uint32, c_float]
    library.spdf_d2d_stroke_path.restype = c_int32
    library.spdf_d2d_stroke_path_styled.argtypes = [
        c_void_p, c_void_p, c_uint32, c_float, c_void_p]
    library.spdf_d2d_stroke_path_styled.restype = c_int32
    library.spdf_d2d_fill_linear_gradient.argtypes = [
        c_void_p, c_void_p, c_float, c_float, c_float, c_float,
        POINTER(_GradientStop), c_uint32]
    library.spdf_d2d_fill_linear_gradient.restype = c_int32
    library.spdf_d2d_fill_radial_gradient.argtypes = [
        c_void_p, c_void_p, c_float, c_float, c_float, c_float,
        c_float, c_float, POINTER(_GradientStop), c_uint32]
    library.spdf_d2d_fill_radial_gradient.restype = c_int32
    library.spdf_d2d_create_scene.argtypes = [
        c_void_p, POINTER(_SceneCommand), c_uint32, POINTER(c_void_p)]
    library.spdf_d2d_create_scene.restype = c_int32
    library.spdf_d2d_draw_scene.argtypes = [
        c_void_p, c_void_p, POINTER(_Transform)]
    library.spdf_d2d_draw_scene.restype = c_int32
    library.spdf_d2d_draw_scene_preview.argtypes = [
        c_void_p, c_void_p, POINTER(_Transform)]
    library.spdf_d2d_draw_scene_preview.restype = c_int32
    library.spdf_d2d_draw_scene_cached.argtypes = [
        c_void_p, c_void_p, POINTER(_Transform)]
    library.spdf_d2d_draw_scene_cached.restype = c_int32
    for name in ("spdf_d2d_request_sharp", "spdf_d2d_draw_sharp", "spdf_d2d_draw_sharp_partial"):
        function = getattr(library, name)
        function.argtypes = [c_void_p, c_void_p, POINTER(_Transform)]
        function.restype = c_int32
    tile_backends = getattr(library, "spdf_d2d_take_drawn_tile_backends", None)
    if tile_backends is not None:
        tile_backends.argtypes = [c_void_p]
        tile_backends.restype = c_uint32
    event = getattr(library, "spdf_d2d_sharp_event", None)
    if event is not None:
        event.argtypes = [c_void_p]
        event.restype = c_void_p
    library.spdf_d2d_sharp_status.argtypes = [c_void_p]
    library.spdf_d2d_sharp_status.restype = c_int32
    margin_pending = getattr(library, "spdf_d2d_sharp_margin_pending", None)
    if margin_pending is not None:
        margin_pending.argtypes = [c_void_p]
        margin_pending.restype = c_int32
    library.spdf_d2d_cancel_sharp.argtypes = [c_void_p]
    library.spdf_d2d_cancel_sharp.restype = None
    library.spdf_d2d_end_frame.argtypes = [c_void_p]
    library.spdf_d2d_end_frame.restype = c_int32
    timed_frame = getattr(library, "spdf_d2d_end_frame_timed", None)
    if timed_frame is not None:
        timed_frame.argtypes = [c_void_p, POINTER(c_double)]
        timed_frame.restype = c_int32
    library.spdf_d2d_destroy_bitmap.argtypes = [c_void_p]
    library.spdf_d2d_destroy_bitmap.restype = None
    library.spdf_d2d_destroy_path.argtypes = [c_void_p]
    library.spdf_d2d_destroy_path.restype = None
    library.spdf_d2d_destroy_stroke_style.argtypes = [c_void_p]
    library.spdf_d2d_destroy_stroke_style.restype = None
    library.spdf_d2d_destroy_scene.argtypes = [c_void_p]
    library.spdf_d2d_destroy_scene.restype = None
    library.spdf_d2d_destroy_surface.argtypes = [c_void_p]
    library.spdf_d2d_destroy_surface.restype = None
    return library


def _check_hresult(result, operation):
    if result < 0:
        raise OSError("%s failed: HRESULT 0x%08X" %
                      (operation, result & 0xffffffff))


@lru_cache(maxsize=1)
def _image_unpacker():
    from . import _path_packer
    return ctypes.CDLL(_path_packer.__file__).leaflet_unpack_image


class D2DSurface:
    """Own one native swap chain without owning the target HWND."""

    supports_retained_scenes = True
    supports_video_memory_query = True

    def __init__(self, hwnd, width, height, dpi=96.0, path=None):
        library_path = Path(path) if path is not None else _library_path()
        self._library = _load_library(library_path)
        self._handle = c_void_p()
        self._bitmaps = set()
        self._paths = set()
        self._stroke_styles = set()
        self._scenes = set()
        self._document_night_lut_ready = False
        native = _NativeInfo()
        native.struct_size = ctypes.sizeof(_NativeInfo)
        result = self._library.spdf_d2d_create_surface(
            int(hwnd), max(1, int(width)), max(1, int(height)), float(dpi),
            byref(native), byref(self._handle))
        _check_hresult(result, "Direct2D surface creation")
        self.info = D2DBackendInfo(
            True,
            DRIVER_NAMES.get(native.driver, "unknown"),
            native.feature_level,
            native.adapter_name,
            native.last_hresult)

    @property
    def closed(self):
        return not bool(self._handle)

    def resize(self, width, height, dpi=96.0):
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        result = self._library.spdf_d2d_resize_surface(
            self._handle, max(1, int(width)), max(1, int(height)), float(dpi))
        _check_hresult(result, "Direct2D surface resize")

    def video_memory(self):
        """Return this process's DXGI budget/usage, or None on older drivers."""
        function = getattr(self._library, 'spdf_d2d_video_memory', None)
        if function is None or self.closed:
            return None
        function.argtypes = [c_void_p, POINTER(c_uint64), POINTER(c_uint64)]
        function.restype = c_int32
        budget, usage = c_uint64(), c_uint64()
        if function(self._handle, byref(budget), byref(usage)) < 0:
            return None
        return budget.value, usage.value

    def memory_statistics(self):
        """Tracked native cache bytes; driver allocations are reported separately."""
        function = getattr(self._library, 'spdf_d2d_memory_statistics', None)
        if function is None or self.closed:
            return None
        function.argtypes = [c_void_p, POINTER(c_uint64), c_uint32]
        function.restype = c_int32
        values = (c_uint64 * 8)()
        _check_hresult(function(self._handle, values, 8), "GPU memory diagnostics")
        return dict(zip(('raster_bytes', 'scratch_bytes', 'storage_bytes', 'composite_bytes',
                         'sharp_atlas_bytes', 'published_tile_bytes', 'raster_count', 'idle_worker'), values))

    def clear(self, argb):
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        result = self._library.spdf_d2d_clear_surface(
            self._handle, int(argb) & 0xffffffff)
        _check_hresult(result, "Direct2D frame presentation")

    def create_bitmap_bgra(self, pixels, width, height, stride=None):
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        width, height = int(width), int(height)
        stride = int(stride if stride is not None else width * 4)
        data = bytes(pixels)
        if width <= 0 or height <= 0 or stride < width * 4 or \
                len(data) < stride * height:
            raise ValueError("invalid BGRA bitmap dimensions or stride")
        # CreateBitmap synchronously copies from const void*. Keep immutable
        # bytes alive through the call instead of copying the whole image into
        # a ctypes array first. bytes() above still snapshots mutable callers.
        buffer = ctypes.cast(ctypes.c_char_p(data), POINTER(c_ubyte))
        handle = c_void_p()
        result = self._library.spdf_d2d_create_bitmap(
            self._handle, buffer, width, height, stride, byref(handle))
        _check_hresult(result, "Direct2D bitmap creation")
        bitmap = D2DBitmap(self, handle, width, height)
        self._bitmaps.add(bitmap)
        return bitmap

    def create_path(self, commands, *, even_odd=False):
        """Create an immutable Direct2D geometry from compact path commands.

        Commands are ``(kind, coordinates...)`` where kind is ``move``,
        ``line``, ``cubic``, or ``close``.
        """
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        array = _path_array(commands)
        handle = c_void_p()
        result = self._library.spdf_d2d_create_path(
            self._handle, array, len(array), bool(even_odd),
            byref(handle))
        _check_hresult(result, "Direct2D path creation")
        path = D2DPath(self, handle)
        self._paths.add(path)
        return path

    def create_geometry_group(self, instances, *, even_odd=False):
        """Create one immutable geometry from transformed path instances."""
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        instances = tuple(instances)
        if not instances:
            raise ValueError("Direct2D geometry group cannot be empty")
        handles = (c_void_p * len(instances))()
        transforms = (_Transform * len(instances))()
        for index, (path, matrix) in enumerate(instances):
            if path.closed or path._surface is not self:
                raise ValueError("path does not belong to this Direct2D surface")
            if len(matrix) != 6:
                raise ValueError("invalid Direct2D geometry transform")
            handles[index] = path._handle
            transforms[index] = _Transform(*map(float, matrix))
        handle = c_void_p()
        result = self._library.spdf_d2d_create_geometry_group(
            self._handle, handles, transforms, len(instances), bool(even_odd),
            byref(handle))
        _check_hresult(result, "Direct2D geometry group creation")
        group = D2DPath(self, handle)
        self._paths.add(group)
        return group

    def create_stroke_style(self, style):
        """Create a Direct2D cap, join and custom-dash resource."""
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        start_cap, dash_cap, end_cap, line_join, miter_limit, dash_offset, \
            dash_values = style
        dash_values = tuple(float(value) for value in dash_values)
        dash_array = ((c_float * len(dash_values))(*dash_values)
                      if dash_values else None)
        handle = c_void_p()
        result = self._library.spdf_d2d_create_stroke_style(
            self._handle, int(start_cap), int(dash_cap), int(end_cap),
            int(line_join), float(miter_limit), float(dash_offset),
            dash_array, len(dash_values), byref(handle))
        _check_hresult(result, "Direct2D stroke style creation")
        created = D2DStrokeStyle(self, handle)
        self._stroke_styles.add(created)
        return created

    def create_stroked_path(self, path, width, style=None):
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        if path.closed or path._surface is not self:
            raise ValueError("path does not belong to this Direct2D surface")
        if style is not None and (style.closed or style._surface is not self):
            raise ValueError(
                "stroke style does not belong to this Direct2D surface")
        handle = c_void_p()
        result = self._library.spdf_d2d_create_stroked_path(
            self._handle, path._handle, float(width),
            None if style is None else style._handle, byref(handle))
        _check_hresult(result, "Direct2D stroked path creation")
        created = D2DPath(self, handle)
        self._paths.add(created)
        return created

    def create_scene(self, width, height, draws):
        """Copy an immutable page display list into the native renderer."""
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        commands = []
        data_arrays = []

        def append(kind, *, resource=None, style=None, transform=None,
                   values=(), uint_values=(), data=None):
            command = _SceneCommand()
            command.type = kind
            if transform is not None:
                if len(transform) != 6:
                    raise ValueError("invalid Direct2D scene transform")
                command.flags = 1
                command.transform = _Transform(*map(float, transform))
            if resource is not None:
                if resource.closed or resource._surface is not self:
                    raise ValueError("scene resource does not belong to this surface")
                command.resource = resource._handle
            if style is not None:
                if style.closed or style._surface is not self:
                    raise ValueError("scene style does not belong to this surface")
                command.stroke_style = style._handle
            for index, value in enumerate(values):
                command.values[index] = float(value)
            for index, value in enumerate(uint_values):
                command.uint_values[index] = int(value) & 0xffffffff
            if data is not None:
                data_arrays.append(data)
                command.data = ctypes.cast(data, c_void_p)
                command.data_count = len(data)
            commands.append(command)

        append(1, values=(0, 0, width, height), uint_values=(0xffffffff,))
        for kind, resource, *values in draws:
            if kind == "clip_group_push":
                append(8, resource=resource, transform=values[0])
            elif kind == "clip_group_pop":
                append(9)
            elif kind == "rect_clip_push":
                append(19, transform=values[0], values=values[1])
            elif kind == "rect_clip_pop":
                append(20)
            elif kind == "clip_push":
                append(2, resource=resource, transform=values[0])
            elif kind == "clip_pop":
                append(3)
            elif kind == "group_push":
                append(4, values=(resource,))
            elif kind == "group_pop":
                append(5)
            elif kind == "composite_push":
                append(6, values=(values[0],),
                       uint_values=(resource, int(bool(values[1])) |
                                    (2 if len(values) > 2 and not values[2] else 0)))
            elif kind == "composite_pop":
                append(7)
            elif kind in ("mask_begin", "composite_mask_begin"):
                area, luminosity, background_argb = resource, *values
                if kind == "composite_mask_begin" and luminosity:
                    self._ensure_luminosity_table()
                append(10 if kind == "mask_begin" else 12, values=area,
                       uint_values=(bool(luminosity), background_argb))
            elif kind in ("mask_end", "composite_mask_end"):
                table = ((c_float * len(resource))(*map(float, resource))
                         if resource else None)
                append(11 if kind == "mask_end" else 13, data=table)
            elif kind == "image":
                opacity, transform, interpolate = values
                append(14, resource=resource, transform=transform,
                       values=(0, 0, 1, 1, opacity),
                       uint_values=(bool(interpolate),))
            elif kind == "linear_gradient":
                start, end, stops, transform = values
                native_stops = self._gradient_stops(stops)
                append(17, resource=resource, transform=transform,
                       values=(*start, *end), data=native_stops)
            elif kind == "radial_gradient":
                center, origin, radius, stops, transform = values
                native_stops = self._gradient_stops(stops)
                append(18, resource=resource, transform=transform,
                       values=(*center, *origin, *radius), data=native_stops)
            elif kind == "path":
                fill_argb, stroke_argb, stroke_width, transform, style = values
                if fill_argb is not None:
                    append(15, resource=resource, transform=transform,
                           uint_values=(fill_argb,))
                if stroke_argb is not None:
                    append(16, resource=resource, style=style,
                           transform=transform, values=(stroke_width,),
                           uint_values=(stroke_argb,))
            else:
                raise ValueError("unsupported Direct2D scene command")
        array = (_SceneCommand * len(commands))(*commands)
        handle = c_void_p()
        _check_hresult(self._library.spdf_d2d_create_scene(
            self._handle, array, len(commands), byref(handle)),
            "Direct2D retained scene creation")
        scene = D2DScene(self, handle)
        self._scenes.add(scene)
        return scene

    @property
    def supports_packed_images(self):
        if not hasattr(self._library, 'spdf_d2d_import_packed_rust_scene'):
            return False
        try:
            _image_unpacker()
        except (AttributeError, ImportError, OSError):
            return False
        return True

    def create_rust_scene(self, compiled, width, height):
        """Upload the owned Rust compiler packet through one native adapter call."""
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        packed = getattr(compiled, 'packed_images', False)
        symbol = 'spdf_d2d_import_packed_rust_scene' if packed else 'spdf_d2d_import_rust_scene'
        function = getattr(self._library, symbol, None)
        if function is None:
            raise RuntimeError("native renderer has no Rust scene import adapter")
        if compiled.requires_luminosity:
            self._ensure_luminosity_table()
        payload = compiled.to_bytes()
        argtypes = [c_void_p, c_void_p, c_size_t, c_float, c_float, POINTER(c_void_p)]
        decoder = ()
        if packed:
            argtypes.append(c_void_p)
            decoder = (ctypes.cast(_image_unpacker(), c_void_p),)
        function.argtypes = argtypes
        function.restype = c_int32
        handle = c_void_p()
        _check_hresult(function(self._handle, ctypes.c_char_p(payload), len(payload),
                               float(width), float(height), byref(handle), *decoder),
                       "Rust compiled scene upload")
        result = D2DScene(self, handle)
        self._scenes.add(result)
        return result

    def draw_scene_preview(self, scene, transform):
        """Reuse a GPU raster during zoom, without allocating another scale."""
        if self.closed or (scene is not None and (scene.closed or scene._surface is not self)):
            raise ValueError("scene does not belong to this Direct2D surface")
        if len(transform) != 6:
            raise ValueError("invalid Direct2D scene transform")
        native = _Transform(*map(float, transform))
        result = self._library.spdf_d2d_draw_scene_preview(
            self._handle, scene._handle if scene is not None else None, byref(native))
        _check_hresult(result, "Direct2D zoom preview")
        return result == 0

    def retain_scene_overview(self, scene=None):
        """Transfer a full-page GPU bitmap before closing its scene."""
        function = getattr(self._library, 'spdf_d2d_retain_scene_overview', None)
        if function is None:
            return False
        if self.closed or (scene is not None and (scene.closed or scene._surface is not self)):
            raise ValueError("scene does not belong to this Direct2D surface")
        function.argtypes = [c_void_p, c_void_p]
        function.restype = c_int32
        result = function(self._handle, scene._handle if scene is not None else None)
        _check_hresult(result, "Direct2D zoom overview retention")
        return result == 0

    def draw_scene(self, scene, transform, *, reuse_groups=False):
        """Replay at this scale, optionally reusing display-only group snapshots."""
        if self.closed or scene.closed or scene._surface is not self:
            raise ValueError("scene does not belong to this Direct2D surface")
        if len(transform) != 6:
            raise ValueError("invalid Direct2D scene transform")
        native = _Transform(*map(float, transform))
        draw = (self._library.spdf_d2d_draw_scene_cached if reuse_groups else
                self._library.spdf_d2d_draw_scene)
        _check_hresult(draw(
            self._handle, scene._handle, byref(native)),
            "Direct2D retained scene replay")

    def _sharp_scene_call(self, name, scene, transform):
        if self.closed or scene.closed or scene._surface is not self:
            raise ValueError("scene does not belong to this Direct2D surface")
        if len(transform) != 6:
            raise ValueError("invalid Direct2D scene transform")
        native = _Transform(*map(float, transform))
        result = getattr(self._library, name)(self._handle, scene._handle, byref(native))
        _check_hresult(result, "Direct2D sharp frame")
        return result == 0

    def request_sharp_scene(self, scene, transform):
        """Queue exact GPU composition on a separate context; never wait here."""
        started = dev_trace.sharp_start()
        pending = self._sharp_scene_call("spdf_d2d_request_sharp", scene, transform)
        if pending and started is not None:
            dev_trace.sharp_requested(self, (scene._handle.value, tuple(transform)), started)
        return pending

    def draw_sharp_scene(self, scene, transform):
        return self._sharp_scene_call("spdf_d2d_draw_sharp", scene, transform)

    def draw_sharp_partial(self, scene, transform):
        """Overlay completed sharp tiles on the fast page frame."""
        return self._sharp_scene_call("spdf_d2d_draw_sharp_partial", scene, transform)

    def take_drawn_tile_backends(self):
        query = getattr(self._library, "spdf_d2d_take_drawn_tile_backends", None)
        return query(self._handle) if query is not None and not self.closed else 0

    def take_sharp_event(self):
        duplicate = getattr(self._library, "spdf_d2d_sharp_event", None)
        return duplicate(self._handle) if duplicate and not self.closed else 0

    def sharp_status(self):
        if self.closed:
            return 0
        result = self._library.spdf_d2d_sharp_status(self._handle)
        if result not in (1, 3):
            outcome = "완료" if result == 2 else "실패" if result < 0 else "취소"
            dev_trace.sharp_finish(self, outcome)
        _check_hresult(result, "Direct2D sharp frame preparation")
        return result

    def sharp_margin_pending(self):
        query = getattr(self._library, "spdf_d2d_sharp_margin_pending", None)
        return bool(query is not None and not self.closed and query(self._handle))

    def cancel_sharp(self):
        if not self.closed:
            self._library.spdf_d2d_cancel_sharp(self._handle)
            dev_trace.sharp_finish(self, "취소")

    def release_document_night(self):
        setter = getattr(self._library, 'spdf_d2d_set_document_night_lut', None)
        if setter is not None and not self.closed:
            setter.argtypes = [c_void_p, c_void_p, c_uint32, c_uint32]
            setter.restype = c_int32
            _check_hresult(setter(self._handle, None, 0, 0), 'release document night resources')
        self._document_night_lut_ready = False

    def apply_document_night(self, pages):
        """One native GPU postprocess call; retained scene/raster caches stay original."""
        function = getattr(self._library, 'spdf_d2d_apply_document_night', None)
        setter = getattr(self._library, 'spdf_d2d_set_document_night_lut', None)
        if function is None or setter is None or not pages:
            return False
        if self.closed:
            raise RuntimeError('Direct2D surface is closed')
        if not self._document_night_lut_ready:
            setter.argtypes = [c_void_p, c_void_p, c_uint32, c_uint32]
            setter.restype = c_int32
            _check_hresult(setter(self._handle, None, 0, 33),
                           'document night color table')
            self._document_night_lut_ready = True
        entries = []
        for mask, transform, width, height in pages:
            if mask.closed or mask._surface is not self:
                raise ValueError('night mask does not belong to this surface')
            entries.append(_NightPage(mask._handle, _Transform(*transform), width, height))
        array = (_NightPage*len(entries))(*entries)
        function.argtypes = [c_void_p, POINTER(_NightPage), c_uint32]
        function.restype = c_int32
        result = function(self._handle, array, len(entries))
        _check_hresult(result, 'document night display')
        return result == 0

    def begin_frame(self, argb=0xffe8e8e8):
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        _check_hresult(
            self._library.spdf_d2d_begin_frame(
                self._handle, int(argb) & 0xffffffff),
            "Direct2D frame start")

    def push_clip_path(self, path):
        if path.closed or path._surface is not self:
            raise ValueError("path does not belong to this Direct2D surface")
        _check_hresult(
            self._library.spdf_d2d_push_clip_path(
                self._handle, path._handle),
            "Direct2D clip push")

    def pop_clip(self):
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        _check_hresult(
            self._library.spdf_d2d_pop_clip(self._handle),
            "Direct2D clip pop")

    def push_opacity_layer(self, opacity):
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        _check_hresult(
            self._library.spdf_d2d_push_opacity_layer(
                self._handle, float(opacity)),
            "Direct2D opacity layer push")

    def pop_layer(self):
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        _check_hresult(
            self._library.spdf_d2d_pop_layer(self._handle),
            "Direct2D layer pop")

    def begin_mask(self, area, luminosity, background_argb):
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        left, top, right, bottom = area
        _check_hresult(
            self._library.spdf_d2d_begin_mask(
                self._handle, float(left), float(top), float(right),
                float(bottom), int(bool(luminosity)),
                int(background_argb) & 0xffffffff),
            "Direct2D mask capture start")

    def _transfer_table(self, transfer):
        if not transfer:
            return None, 0
        values = tuple(float(value) for value in transfer)
        if len(values) < 2:
            raise ValueError("invalid mask transfer table")
        return (c_float * len(values))(*values), len(values)

    def end_mask(self, transfer=()):
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        table, size = self._transfer_table(transfer)
        _check_hresult(
            self._library.spdf_d2d_end_mask(self._handle, table, size),
            "Direct2D mask capture end")

    def begin_composite_group(self, mode, opacity, knockout=False, isolated=True):
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        _check_hresult(self._library.spdf_d2d_begin_composite_group(
            self._handle, int(mode), float(opacity),
            int(bool(knockout)) | (0 if isolated else 2)),
            "Direct2D blend group start")

    def end_composite_group(self):
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        _check_hresult(self._library.spdf_d2d_end_composite_group(
            self._handle), "Direct2D blend group end")

    def begin_clip_group(self, path):
        if self.closed or path.closed or path._surface is not self:
            raise ValueError("clip path does not belong to this Direct2D surface")
        _check_hresult(self._library.spdf_d2d_begin_clip_group(
            self._handle, path._handle), "Direct2D clip group start")

    def end_clip_group(self):
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        _check_hresult(self._library.spdf_d2d_end_clip_group(
            self._handle), "Direct2D clip group end")

    def _ensure_luminosity_table(self):
        from .gpu_color import luminosity_lut
        signature, edge, data = luminosity_lut()
        if getattr(self, "_luminosity_profile", None) != signature:
            buffer = (c_ubyte * len(data)).from_buffer_copy(data)
            _check_hresult(self._library.spdf_d2d_set_luminosity_lut(
                self._handle, buffer, len(data), edge), "Direct2D mask color table")
            self._luminosity_profile = signature

    def begin_composite_mask(self, area, luminosity, background_argb):
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        if luminosity:
            self._ensure_luminosity_table()
        _check_hresult(self._library.spdf_d2d_begin_composite_mask(
            self._handle, *map(float, area), int(bool(luminosity)), int(background_argb)),
            "Direct2D composite mask start")

    def end_composite_mask(self, transfer=()):
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        table, size = self._transfer_table(transfer)
        _check_hresult(self._library.spdf_d2d_end_composite_mask(
            self._handle, table, size),
            "Direct2D composite mask end")

    def read_pixels_bgra(self, width, height):
        """Explicit test/diagnostic readback, never part of ordinary repaint."""
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        size = int(width) * int(height) * 4
        if width <= 0 or height <= 0 or size > 256 * 1024 * 1024:
            raise ValueError("invalid readback size")
        pixels = (c_ubyte * size)()
        _check_hresult(self._library.spdf_d2d_read_pixels(
            self._handle, pixels, size), "Direct2D pixel readback")
        return bytes(pixels)

    def draw_bitmap(self, bitmap, left, top, right, bottom, opacity=1.0, interpolate=True):
        if bitmap.closed or bitmap._surface is not self:
            raise ValueError("bitmap does not belong to this Direct2D surface")
        _check_hresult(
            self._library.spdf_d2d_draw_bitmap(
                self._handle, bitmap._handle, float(left), float(top),
                float(right), float(bottom), float(opacity), int(bool(interpolate))),
            "Direct2D bitmap draw")

    def set_transform(self, m11, m12, m21, m22, dx, dy):
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        _check_hresult(
            self._library.spdf_d2d_set_transform(
                self._handle, float(m11), float(m12), float(m21),
                float(m22), float(dx), float(dy)),
            "Direct2D transform")

    def fill_rect(self, left, top, right, bottom, argb):
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        _check_hresult(
            self._library.spdf_d2d_fill_rect(
                self._handle, float(left), float(top), float(right),
                float(bottom), int(argb) & 0xffffffff),
            "Direct2D rectangle fill")

    def stroke_rect(self, left, top, right, bottom, argb, width=1.0):
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        _check_hresult(
            self._library.spdf_d2d_stroke_rect(
                self._handle, float(left), float(top), float(right),
                float(bottom), int(argb) & 0xffffffff, float(width)),
            "Direct2D rectangle stroke")

    def fill_path(self, path, argb):
        if path.closed or path._surface is not self:
            raise ValueError("path does not belong to this Direct2D surface")
        _check_hresult(
            self._library.spdf_d2d_fill_path(
                self._handle, path._handle, int(argb) & 0xffffffff),
            "Direct2D path fill")

    def stroke_path(self, path, argb, width=1.0, style=None):
        if path.closed or path._surface is not self:
            raise ValueError("path does not belong to this Direct2D surface")
        if style is None:
            result = self._library.spdf_d2d_stroke_path(
                self._handle, path._handle, int(argb) & 0xffffffff,
                float(width))
        else:
            if style.closed or style._surface is not self:
                raise ValueError(
                    "stroke style does not belong to this Direct2D surface")
            result = self._library.spdf_d2d_stroke_path_styled(
                self._handle, path._handle, int(argb) & 0xffffffff,
                float(width), style._handle)
        _check_hresult(result, "Direct2D path stroke")

    @staticmethod
    def _gradient_stops(stops):
        stops = tuple(stops)
        if len(stops) < 2 or len(stops) > 256:
            raise ValueError("invalid Direct2D gradient stop count")
        return (_GradientStop * len(stops))(*(
            _GradientStop(float(position), int(argb) & 0xffffffff)
            for position, argb in stops))

    def fill_linear_gradient(self, path, start, end, stops):
        if path.closed or path._surface is not self:
            raise ValueError("path does not belong to this Direct2D surface")
        native_stops = self._gradient_stops(stops)
        _check_hresult(
            self._library.spdf_d2d_fill_linear_gradient(
                self._handle, path._handle, float(start[0]), float(start[1]),
                float(end[0]), float(end[1]), native_stops,
                len(native_stops)),
            "Direct2D linear gradient fill")

    def fill_radial_gradient(self, path, center, origin, radius, stops):
        if path.closed or path._surface is not self:
            raise ValueError("path does not belong to this Direct2D surface")
        native_stops = self._gradient_stops(stops)
        _check_hresult(
            self._library.spdf_d2d_fill_radial_gradient(
                self._handle, path._handle, float(center[0]), float(center[1]),
                float(origin[0]), float(origin[1]), float(radius[0]),
                float(radius[1]), native_stops, len(native_stops)),
            "Direct2D radial gradient fill")

    def end_frame(self):
        if self.closed:
            raise RuntimeError("Direct2D surface is closed")
        timed_end = (getattr(self._library, "spdf_d2d_end_frame_timed", None)
                     if _collect_frame_timings else None)
        if timed_end is None:
            result = self._library.spdf_d2d_end_frame(self._handle)
        else:
            timings = (c_double * 2)()
            result = timed_end(self._handle, timings)
            draw_label = "DX12 Frame Submit" if self.info.feature_level >= 0xC000 else "D2D EndDraw"
            for name, ms in zip((draw_label, "DXGI Present"), timings):
                if ms >= 0:
                    calls, total, shortest, longest = _frame_timings.get(name, (0, 0.0, ms, ms))
                    _frame_timings[name] = calls + 1, total + ms, min(shortest, ms), max(longest, ms)
        _check_hresult(result, "Direct2D frame presentation")

    def close(self):
        if not self.closed:
            for scene in tuple(self._scenes):
                scene.close()
            for bitmap in tuple(self._bitmaps):
                bitmap.close()
            for path in tuple(self._paths):
                path.close()
            for style in tuple(self._stroke_styles):
                style.close()
            self._library.spdf_d2d_destroy_surface(self._handle)
            dev_trace.sharp_finish(self, "취소")
            self._handle = c_void_p()

    def __enter__(self):
        return self

    def __exit__(self, _type, _value, _traceback):
        self.close()

    def __del__(self):
        try:
            self.close()
        except (AttributeError, OSError):
            pass


class D2DBitmap:
    def __init__(self, surface, handle, width, height):
        self._surface = surface
        self._handle = handle
        self.width = width
        self.height = height

    @property
    def closed(self):
        return not bool(self._handle)

    def close(self):
        if not self.closed:
            self._surface._library.spdf_d2d_destroy_bitmap(self._handle)
            self._handle = c_void_p()
            self._surface._bitmaps.discard(self)

    def __del__(self):
        try:
            self.close()
        except (AttributeError, OSError):
            pass


class D2DScene:
    def __init__(self, surface, handle):
        self._surface = surface
        self._handle = handle

    @property
    def closed(self):
        return not bool(self._handle)

    def configure_scratch_cache(self, document, page, raster_scale):
        configure = getattr(self._surface._library, "spdf_d2d_set_scene_scratch_cache", None)
        if self.closed or configure is None or document is None:
            return
        from .paths import user_data_dir
        from .settings import disk_cache_mb
        try:
            key = document.gpu_scene_disk_cache_key(page, raster_scale)
            if not key:
                return
            root = os.path.join(user_data_dir(), "cache", "direct-storage")
            budget = min(disk_cache_mb() * 1024 * 1024 // 8, 128 * 1024 * 1024)
            configure.argtypes = [c_void_p, ctypes.c_wchar_p, ctypes.c_char_p, c_uint64]
            configure.restype = None
            configure(self._handle, root, key.encode("ascii"), budget)
        except (OSError, ValueError):
            pass

    def close(self):
        if not self.closed:
            self._surface._library.spdf_d2d_destroy_scene(self._handle)
            self._handle = c_void_p()
            self._surface._scenes.discard(self)

    def __del__(self):
        try:
            self.close()
        except (AttributeError, OSError):
            pass


class D2DPath:
    def __init__(self, surface, handle):
        self._surface = surface
        self._handle = handle

    @property
    def closed(self):
        return not bool(self._handle)

    def close(self):
        if not self.closed:
            self._surface._library.spdf_d2d_destroy_path(self._handle)
            self._handle = c_void_p()
            self._surface._paths.discard(self)

    def __del__(self):
        try:
            self.close()
        except (AttributeError, OSError):
            pass


class D2DStrokeStyle:
    def __init__(self, surface, handle):
        self._surface = surface
        self._handle = handle

    @property
    def closed(self):
        return not bool(self._handle)

    def close(self):
        if not self.closed:
            self._surface._library.spdf_d2d_destroy_stroke_style(self._handle)
            self._handle = c_void_p()
            self._surface._stroke_styles.discard(self)

    def __del__(self):
        try:
            self.close()
        except (AttributeError, OSError):
            pass


def probe_d2d_backend(path=None):
    """Return capabilities without changing the active rendering backend."""
    if os.name != "nt":
        return D2DBackendInfo(False, reason="Direct2D is available only on Windows")
    library_path = Path(path) if path is not None else _library_path()
    if not library_path.is_file():
        return D2DBackendInfo(False, reason="native renderer is not built")
    try:
        library = _load_library(library_path)
        native = _NativeInfo()
        native.struct_size = ctypes.sizeof(_NativeInfo)
        result = library.spdf_d2d_probe(byref(native))
    except (OSError, AttributeError) as error:
        return D2DBackendInfo(False, reason=str(error))
    return D2DBackendInfo(
        result >= 0,
        DRIVER_NAMES.get(native.driver, "unknown"),
        native.feature_level,
        native.adapter_name,
        native.last_hresult,
        "" if result >= 0 else "Direct2D device initialization failed",
    )
