"""Run each DLL layout in a fresh process because backend selection is cached."""
import ctypes
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from contextlib import closing


@unittest.skipUnless(os.name == "nt", "Windows GPU renderer")
class D2DIsolationTests(unittest.TestCase):
    def test_d2d_only_with_and_without_dx12(self):
        root = Path(__file__).resolve().parents[1]
        binary = root / "native/bin/spdf_d2d_renderer.dll"
        env = dict(os.environ, LEAFLET_DX12_TILES="0", LEAFLET_DX12_COLOR_IMPORT="0",
                   LEAFLET_DIRECT_STORAGE="1")
        with tempfile.TemporaryDirectory() as folder:
            isolated = Path(folder) / binary.name
            shutil.copyfile(binary, isolated)
            for path in (binary, isolated):
                with self.subTest(renderer=path):
                    proc = subprocess.run(
                        [sys.executable, "-X", "faulthandler", "-m", "tests.test_d2d_isolation",
                         "--worker", str(path)], cwd=root, env=env, capture_output=True, timeout=60)
                    self.assertEqual(proc.returncode, 0, (proc.stdout + proc.stderr).decode(errors="replace"))


def exercise(path):
    from pdfeditor import _path_packer, d2d_backend, dev_trace

    user32 = ctypes.WinDLL("user32", use_last_error=True)
    user32.CreateWindowExW.argtypes = [
        ctypes.c_uint32, ctypes.c_wchar_p, ctypes.c_wchar_p, ctypes.c_uint32,
        *([ctypes.c_int] * 4), *([ctypes.c_void_p] * 4),
    ]
    user32.CreateWindowExW.restype = ctypes.c_void_p
    user32.DestroyWindow.argtypes = [ctypes.c_void_p]
    hwnd = user32.CreateWindowExW(
        0, "STATIC", "d2d isolation test", 0, 0, 0, 256, 256,
        None, None, None, None,
    )
    check = unittest.TestCase()
    check.assertTrue(hwnd)
    loaded = ctypes.WinDLL("kernel32").GetModuleHandleW
    loaded.argtypes = [ctypes.c_wchar_p]
    loaded.restype = ctypes.c_void_p
    name = "leaflet_dx12_experiment.dll"
    try:
        check.assertIsNone(loaded(name))
        _path_packer.gpu_start_direct_storage_probe()
        d2d_backend.start_direct_storage_probe()
        check.assertIsNone(dev_trace.gpu_library())
        with closing(d2d_backend.D2DSurface(hwnd, 256, 256, path=path)) as s:
            flags = s._library.spdf_gpu_backend_resources
            flags.argtypes = [ctypes.c_void_p]
            blocked = s._library.spdf_gpu_blocked_dx12_accesses
            check.assertEqual(flags(s._handle), 6)
            xf = (1., 0., 0., 1., 0., 0.)
            with closing(s.create_path([("move", 10, 10), ("line", 200, 10),
                                        ("line", 10, 200), ("close",)])) as shape:
                commands = [("composite_push", 0, 1., True),
                            ("path", shape, 0xff226688, 0xff000000, 2., xf, None),
                            ("composite_pop", None)]
                with closing(s.create_scene(256, 256, commands)) as scene:
                    for sharp in (False, True):
                        if sharp:
                            check.assertTrue(s.request_sharp_scene(scene, xf))
                            deadline = time.monotonic() + 15
                            while s.sharp_status() in (1, 3) and time.monotonic() < deadline:
                                time.sleep(.005)
                            check.assertEqual(s.sharp_status(), 2)
                        s.begin_frame(0xffffffff)
                        try:
                            if sharp:
                                check.assertTrue(s.draw_sharp_scene(scene, xf))
                            else:
                                s.draw_scene(scene, xf)
                            check.assertEqual(s.take_drawn_tile_backends(), 1)
                            pixels = s.read_pixels_bgra(256, 256)
                            offset = (30 * 256 + 30) * 4
                            check.assertEqual(pixels[offset:offset+4], bytes.fromhex("886622ff"))
                        finally:
                            s.end_frame()
                        check.assertEqual(flags(s._handle), 6)
                        check.assertIsNone(loaded(name))
        check.assertEqual(blocked(), 0)
        check.assertIsNone(loaded(name))
    finally:
        user32.DestroyWindow(hwnd)


if __name__ == "__main__":
    if sys.argv[1:2] == ["--worker"]:
        exercise(Path(sys.argv[2]))
    else:
        unittest.main()
