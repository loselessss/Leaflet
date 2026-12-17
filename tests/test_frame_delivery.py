import ctypes
import threading
import sys
import time
import unittest

from PyQt5.QtCore import QObject
from PyQt5.QtTest import QTest
from PyQt5.QtWidgets import QApplication

from pdfeditor import _path_packer
from pdfeditor.frame_delivery import FrameDelivery
from tests.test_rust_gpu_surface import _create_hidden_hwnd


@unittest.skipUnless(sys.platform == "win32", "Windows DX12")
class FrameDeliveryTests(unittest.TestCase):
    def test_hold_requires_same_revision_and_all_visible_pages_waiting(self):
        from unittest.mock import Mock

        view = QObject()
        view._document = object()
        view._document_generation = 1
        view._d2d_size = (120, 80)
        view.page_rotation = lambda page: 0
        view._document_night_enabled = False
        view._visible_pages = lambda rect: [1, 2]
        view._visible_scene_rect = lambda: None
        frames = FrameDelivery(view)
        frames.api = Mock()
        frames.hwnd = 1
        frames.pending = True
        frames.displayed = frames._key([1, 2])
        frames.hold_if_waiting(1)
        frames.api.leaflet_hold_frame.assert_not_called()
        frames.hold_if_waiting(2)
        frames.api.leaflet_hold_frame.assert_called_once()
        view._document_generation += 1
        frames.hold_if_waiting(1)
        frames.api.leaflet_hold_frame.assert_called_once()

    def test_present_worker_coalesces_and_signals(self):
        app = QApplication.instance() or QApplication([])
        user32, hwnd = _create_hidden_hwnd()

        class View(QObject):
            finished = redraws = 0
            _document = object()
            _document_generation = 0
            _d2d_size = (64, 64)
            _document_night_enabled = False

            def page_rotation(self, page):
                return 0

            def _visible_scene_rect(self):
                return None

            def _visible_pages(self, rect):
                return [0]

            def viewport(self):
                return self

            def winId(self):
                return hwnd

            def _finish_initial_gpu_frame(self):
                self.finished += 1

            def _update_viewport_widget(self):
                self.redraws += 1

            def _release_d2d_surface(self, **kwargs):
                self.failed = True

        view = View()
        frames = FrameDelivery(view)
        try:
            surface = view._d2d_surface = _path_packer.GpuSurface(hwnd, 64, 64, 96.0)
            try:
                for index in range(3):
                    self.assertTrue(frames.begin(surface))
                    if not frames.pending:
                        self.skipTest("DX12 native swap chain unavailable")
                    color = bytes((10, 20, 30 + index, 255))
                    bmp = surface.create_bitmap_bgra(color * 16, 4, 4, 16)
                    surface.begin_frame()
                    surface.draw_bitmap(bmp, 0, 0, 64, 64)
                    if index == 2:
                        self.assertEqual(surface.read_pixels_bgra(64, 64)[400:404], color)
                    bmp.close()
                    if index == 1:
                        frames.hold_if_waiting(0)
                    else:
                        frames.record_pages({0: "gpu"})
                    surface.end_frame()
                    for _ in range(10):
                        self.assertFalse(frames.begin(surface))
                    if index == 1:
                        frames.epoch += 1
                    deadline = time.monotonic() + 5
                    while frames.pending and time.monotonic() < deadline:
                        QTest.qWait(5)
                    self.assertFalse(frames.pending)
                    self.assertEqual(frames.api.leaflet_frame_status(hwnd), int(index == 1))
                    self.assertEqual(frames.displayed, frames._key([0]))
                    self.assertFalse(getattr(view, "failed", False))
                    self.assertEqual(view.redraws, index + 1)
                    tid = frames.api.leaflet_frame_thread
                    tid.argtypes = (ctypes.c_void_p,)
                    tid.restype = ctypes.c_uint32
                    self.assertNotIn(tid(hwnd), (0, threading.get_native_id()))
                self.assertEqual(view.finished, 2)
            finally:
                frames.reset()
                surface.close()
                app.processEvents()
        finally:
            user32.DestroyWindow(hwnd)
