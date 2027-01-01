import ctypes
import importlib.util
import os
from pathlib import Path
import subprocess
import sys
import time
import unittest

from pdfeditor import _path_packer


def _create_hidden_hwnd(width=64, height=64):
    user32 = ctypes.WinDLL("user32", use_last_error=True)
    user32.CreateWindowExW.argtypes = [
        ctypes.c_uint32, ctypes.c_wchar_p, ctypes.c_wchar_p, ctypes.c_uint32,
        *([ctypes.c_int] * 4), *([ctypes.c_void_p] * 4),
    ]
    user32.CreateWindowExW.restype = ctypes.c_void_p
    user32.DestroyWindow.argtypes = [ctypes.c_void_p]
    hwnd = user32.CreateWindowExW(
        0, "STATIC", "RustGpuSurfaceTest", 0, 0, 0, width, height, None, None, None, None,
    )
    if not hwnd:
        raise ctypes.WinError(ctypes.get_last_error())
    return user32, hwnd


@unittest.skipUnless(os.name == "nt", "DirectX GPU backend requires Windows")
class RustGpuSurfaceTests(unittest.TestCase):
    def test_probe_matches_legacy_d2d_backend(self):
        from pdfeditor.d2d_backend import ABI_VERSION, probe_d2d_backend

        self.assertEqual(_path_packer.GPU_ABI_VERSION, ABI_VERSION)
        rust_info = _path_packer.probe_gpu_backend()
        py_info = probe_d2d_backend()
        self.assertEqual(rust_info.available, py_info.available)
        self.assertEqual(rust_info.driver, py_info.driver)
        self.assertEqual(rust_info.feature_level, py_info.feature_level)
        self.assertEqual(rust_info.adapter_name, py_info.adapter_name)
        self.assertEqual(rust_info.hresult, py_info.hresult)

    def test_production_imports_do_not_load_d2d_backend(self):
        if importlib.util.find_spec("PyQt5") is not None:
            script = (
                "import sys; "
                "from PyQt5.QtWidgets import QApplication; "
                "app = QApplication([]); "
                "import pdfeditor.reader_widget; "
                "import pdfeditor.app; "
                "import pdfeditor.gpu_report; "
                "import pdfeditor.dev_function_inspector; "
                "assert 'pdfeditor.d2d_backend' not in sys.modules, list(sys.modules); "
                "assert 'pdfeditor.reader_prefetch' not in sys.modules"
            )
        else:
            script = (
                "import sys; "
                "import pdfeditor.gpu_report; "
                "import pdfeditor.dev_function_inspector; "
                "import pdfeditor.native_scene_worker; "
                "assert 'pdfeditor.d2d_backend' not in sys.modules, list(sys.modules); "
                "assert 'pdfeditor.reader_prefetch' not in sys.modules"
            )
        env = dict(os.environ)
        env.setdefault("QT_QPA_PLATFORM", "offscreen")
        completed = subprocess.run(
            [sys.executable, "-c", script],
            cwd=str(Path(__file__).resolve().parent.parent),
            env=env,
            capture_output=True,
            text=True,
        )
        self.assertEqual(completed.returncode, 0, completed.stderr or completed.stdout)

    @unittest.skipUnless(
        importlib.util.find_spec("PyQt5") is not None,
        "PyQt5 is required for legacy dev_function_inspector",
    )
    def test_classify_logical_module_maps_rust_gpu_surface(self):
        from pdfeditor.dev_function_inspector import classify_logical_module
        self.assertEqual(
            classify_logical_module(None, None, is_c_call=True, qualname="GpuSurface.begin_frame"),
            "Present",
        )
        self.assertEqual(
            classify_logical_module(None, None, is_c_call=True, qualname="GpuSurface.end_frame"),
            "Present",
        )
        self.assertEqual(
            classify_logical_module(None, None, is_c_call=True, qualname="GpuSurface.create_rust_scene"),
            "GPU Upload",
        )
        self.assertEqual(
            classify_logical_module(None, None, is_c_call=True, qualname="GpuScene.configure_scratch_cache"),
            "GPU Upload",
        )
        self.assertEqual(
            classify_logical_module(None, None, is_c_call=True, qualname="GpuSurface.draw_scene"),
            "GPU Worker",
        )
        self.assertEqual(
            classify_logical_module(None, None, is_c_call=True, qualname="probe_gpu_backend"),
            "CPU Orchestrator",
        )

    def test_surface_drawing_readback_scene_sharp_and_timings(self):
        info = _path_packer.probe_gpu_backend()
        if not info.available:
            self.skipTest(info.reason or "GPU backend unavailable")
        user32, hwnd = _create_hidden_hwnd(64, 64)
        try:
            _path_packer.gpu_reset_frame_timings()
            _path_packer.gpu_set_frame_timing_enabled(True)
            surface = _path_packer.GpuSurface(hwnd, 64, 64, 96.0)
            self.addCleanup(surface.close)
            self.assertFalse(surface.closed)
            self.assertTrue(surface.supports_retained_scenes)
            self.assertTrue(surface.supports_video_memory_query)

            surface.begin_frame(0xffffffff)
            surface.fill_rect(4, 4, 28, 28, 0xff224488)
            surface.stroke_rect(30, 30, 60, 60, 0xff884422, 2.0)
            pixels = surface.read_pixels_bgra(64, 64)
            surface.end_frame()
            self.assertEqual(len(pixels), 64 * 64 * 4)

            row = 10 * 64 * 4 + 10 * 4
            self.assertEqual(pixels[row:row + 4], bytes((0x88, 0x44, 0x22, 0xff)))

            bmp = surface.create_bitmap_bgra(bytes((0x11, 0x22, 0x33, 0xff)) * 16, 4, 4, 16)
            self.assertFalse(bmp.closed)
            bmp.close()
            self.assertTrue(bmp.closed)

            import pymupdf
            from pdfeditor.rust_scene_compiler import compile_vector_page

            doc = pymupdf.open()
            page = doc.new_page(width=64, height=64)
            page.draw_rect(pymupdf.Rect(8, 8, 56, 56), color=(0, 0, 1), fill=(1, 0, 0))
            compiled = compile_vector_page(page, raster_scale=1.0)
            doc.close()

            scene = surface.create_rust_scene(compiled, 64.0, 64.0)
            self.assertFalse(scene.closed)

            # A slow frame evicts the scene even when no fast frame preceded it.
            from types import SimpleNamespace
            from weakref import WeakKeyDictionary
            view = SimpleNamespace(_zoom_vector_headroom=WeakKeyDictionary(),
                                   _d2d_size=(64, 64), zoom=1.0)
            record = _path_packer.reader_record_zoom_frame
            record(view, [scene], .05, .03, .01)
            record(view, [scene], .005, .03, .01)
            self.assertTrue(_path_packer.reader_zoom_headroom(view, scene, 1.1))
            record(view, [scene], .05, .03, .01)
            self.assertFalse(_path_packer.reader_zoom_headroom(view, scene, 1.1))

            surface.begin_frame(0xffffffff)
            surface.draw_scene(scene, (1.0, 0.0, 0.0, 1.0, 0.0, 0.0), True)
            scene_pixels = surface.read_pixels_bgra(64, 64)
            surface.end_frame()
            self.assertEqual(len(scene_pixels), 64 * 64 * 4)
            if info.is_dx12:
                self.assertNotEqual(surface.take_drawn_tile_backends() & 2, 0)

            if surface.request_sharp_scene(scene, (1.0, 0.0, 0.0, 1.0, 0.0, 0.0)):
                deadline = time.monotonic() + 10.0
                while surface.sharp_status() in (1, 3) and time.monotonic() < deadline:
                    time.sleep(0.008)
                surface.begin_frame(0xffffffff)
                self.assertTrue(surface.draw_sharp_scene(scene, (1.0, 0.0, 0.0, 1.0, 0.0, 0.0)))
                surface.end_frame()

            stats = _path_packer.gpu_frame_timing_stats()
            self.assertTrue(stats)
            if info.driver == "hardware":
                mem = surface.video_memory()
                self.assertIsNotNone(mem)
            scene.close()
            self.assertTrue(scene.closed)
            surface.close()
            self.assertTrue(surface.closed)
        finally:
            _path_packer.gpu_set_frame_timing_enabled(False)
            _path_packer.gpu_reset_frame_timings()
            user32.DestroyWindow(hwnd)

    def test_rapid_zoom_sharp_cancel_does_not_remove_device(self):
        info = _path_packer.probe_gpu_backend()
        if not info.available:
            self.skipTest(info.reason or "GPU backend unavailable")
        import pymupdf
        from pdfeditor.rust_scene_compiler import compile_vector_page

        user32, hwnd = _create_hidden_hwnd(640, 480)
        try:
            surface = _path_packer.GpuSurface(hwnd, 640, 480, 96.0)
            self.addCleanup(surface.close)
            doc = pymupdf.open()
            page = doc.new_page(width=400, height=400)
            for idx in range(24):
                x0 = 10 + idx * 8
                page.draw_rect(
                    pymupdf.Rect(x0, 20, x0 + 60, 120),
                    color=(0, 0.2, 0.8),
                    fill=(0.9, 0.3, 0.1),
                    fill_opacity=0.6,
                )
            compiled = compile_vector_page(page, raster_scale=1.0)
            doc.close()
            scene = surface.create_rust_scene(compiled, 400.0, 400.0)
            for i in range(40):
                z = 0.5 + (i % 8) * 0.45
                transform = (z, 0.0, 0.0, z, -i * 9.0, -i * 6.0)
                surface.begin_frame(0xffffffff)
                surface.draw_scene(scene, transform, True)
                surface.end_frame()
                surface.request_sharp_scene(scene, transform)
                if i % 2 == 0:
                    time.sleep(0.01)
                    if surface.sharp_status() in (2, 3):
                        surface.begin_frame(0xffffffff)
                        surface.draw_sharp_scene(scene, transform)
                        surface.end_frame()
                if i % 4 == 0:
                    surface.cancel_sharp()
            scene.close()
            surface.close()
        finally:
            user32.DestroyWindow(hwnd)


if __name__ == "__main__":
    unittest.main()
