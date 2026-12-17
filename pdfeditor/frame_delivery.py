"""Qt handoff for the native DX12 presentation worker."""
import ctypes
import sys
from functools import lru_cache

from PyQt5.QtCore import QObject


@lru_cache(maxsize=1)
def frame_api():
    # Bind the exact module already loaded by the Rust GPU surface.
    kernel = ctypes.WinDLL("kernel32")
    kernel.GetModuleHandleW.argtypes = (ctypes.c_wchar_p,)
    kernel.GetModuleHandleW.restype = ctypes.c_void_p
    module = kernel.GetModuleHandleW("spdf_d2d_renderer.dll")
    if not module:
        raise RuntimeError("DX12 renderer is not loaded")
    dll = ctypes.CDLL("spdf_d2d_renderer.dll", handle=module)
    dll.leaflet_frame_event.argtypes = (ctypes.c_void_p,)
    dll.leaflet_frame_event.restype = ctypes.c_void_p
    dll.leaflet_frame_status.argtypes = (ctypes.c_void_p,)
    dll.leaflet_frame_status.restype = ctypes.c_int32
    dll.leaflet_hold_frame.argtypes = (ctypes.c_void_p,)
    dll.leaflet_hold_frame.restype = None
    return dll


class FrameDelivery(QObject):
    def __init__(self, view):
        super().__init__(view)
        self.surface = None
        self.source = None
        self.pending = self.dirty = False
        self.epoch = 0
        self.waiting = set()
        self.displayed = self.candidate = None

    def reset(self):
        self.epoch += 1
        self.displayed = self.candidate = None
        self.surface = None
        self.pending = self.dirty = False
        if self.source is not None:
            self.source.setEnabled(False)
            self.source.deleteLater()
            self.source = None

    def begin(self, surface):
        if sys.platform != "win32":
            return True
        if surface is not self.surface:
            self.reset()
            from PyQt5.QtCore import QWinEventNotifier
            from .sharp_events import _close
            self.hwnd = int(self.parent().viewport().winId())
            self.api = frame_api()
            handle = self.api.leaflet_frame_event(self.hwnd)
            if handle:
                try:
                    self.source = QWinEventNotifier(handle, self)
                except Exception:
                    _close(handle)
                    raise
                self.source.destroyed.connect(lambda: _close(handle))
                self.source.activated.connect(self._complete)
            self.surface = surface
        if self.pending:
            self.dirty = True
            return False
        self.pending = self.source is not None
        self.waiting.clear()
        self.submitted = self.epoch
        self.candidate = None
        return True

    def _key(self, pages):
        view = self.parent()
        return (id(view._document), view._document_generation, view._d2d_size,
                tuple((p, view.page_rotation(p)) for p in sorted(pages)),
                view._document_night_enabled)

    def record_pages(self, pages):
        if pages and not self.waiting:
            self.candidate = self._key(pages)

    def hold_if_waiting(self, page):
        if not self.pending:
            return
        self.waiting.add(page)
        if self.displayed is None or self.displayed != self._key(self.waiting):
            return
        view = self.parent()
        if set(view._visible_pages(view._visible_scene_rect())) == self.waiting:
            self.api.leaflet_hold_frame(self.hwnd)

    def _complete(self, *args):
        view = self.parent()
        if (self.sender() is not self.source or not self.pending
                or view._d2d_surface is not self.surface):
            return
        result = self.api.leaflet_frame_status(self.hwnd)
        if result == -2147483638:  # E_PENDING
            return
        self.pending = False
        repaint, self.dirty = self.dirty, False
        if result < 0:
            view._backend_failure = f"DX12 Present failed (0x{result & 0xffffffff:08X})"
            view._release_d2d_surface(disable=True)
            return
        # S_FALSE means the worker retired a placeholder without presenting it.
        if result != 1:
            self.displayed = self.candidate
        if self.submitted == self.epoch:
            view._finish_initial_gpu_frame()
        if repaint:
            view._update_viewport_widget()
