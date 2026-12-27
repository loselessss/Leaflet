"""Verify the C++ Native Qt 6 + DX12 shell binary and MuPDF bridge extensions."""

import ctypes
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

import pymupdf


ROOT = Path(__file__).resolve().parents[1]
NATIVE_BIN = ROOT / "native" / "bin"
QT_SHELL_EXE = NATIVE_BIN / "qt_shell" / "leaflet-qt.exe"
BRIDGE_DLL = NATIVE_BIN / "leaflet_mupdf_path.dll"


def _pe_imported_dlls(exe_path: Path) -> list[str]:
    """Read imported DLL names from a PE32+ executable without third-party tools."""
    data = exe_path.read_bytes()
    if data[:2] != b"MZ":
        raise ValueError("Not a PE binary")
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe_off:pe_off + 4] != b"PE\0\0":
        raise ValueError("Invalid PE header")
    num_sections = struct.unpack_from("<H", data, pe_off + 6)[0]
    opt_size = struct.unpack_from("<H", data, pe_off + 20)[0]
    opt_off = pe_off + 24
    magic = struct.unpack_from("<H", data, opt_off)[0]
    if magic != 0x20B:  # PE32+
        raise ValueError("Expected PE32+ image")
    # DataDirectory[1] is Import Table (offset 112 + 8 = 120 from OptionalHeader start)
    import_rva, import_size = struct.unpack_from("<II", data, opt_off + 120)
    if import_rva == 0 or import_size == 0:
        return []
    sec_off = opt_off + opt_size
    sections = []
    for i in range(num_sections):
        entry = sec_off + i * 40
        vsize, vaddr, rsize, rptr = struct.unpack_from("<IIII", data, entry + 8)
        sections.append((vaddr, max(vsize, rsize), rptr))

    def rva_to_offset(rva: int) -> int:
        for vaddr, span, rptr in sections:
            if vaddr <= rva < vaddr + span:
                return rptr + (rva - vaddr)
        raise ValueError(f"Unmapped RVA 0x{rva:x}")

    names = []
    desc_off = rva_to_offset(import_rva)
    while True:
        orig_first, _ts, _fwd, name_rva, first_thunk = struct.unpack_from("<IIIII", data, desc_off)
        if orig_first == 0 and name_rva == 0 and first_thunk == 0:
            break
        name_off = rva_to_offset(name_rva)
        end = data.index(b"\0", name_off)
        names.append(data[name_off:end].decode("ascii", errors="replace").lower())
        desc_off += 20
    return names


@unittest.skipUnless(os.name == "nt", "Windows native Qt shell tests")
class NativeQtShellTests(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.addCleanup(self.folder.cleanup)
        self.pdf_path = Path(self.folder.name) / "한글 sample.pdf"
        with pymupdf.open() as doc:
            p0 = doc.new_page(width=420, height=580)
            p0.insert_text((40, 80), "Native Qt DX12 Page 1")
            p0.draw_rect((40, 120, 220, 220), color=(0, 0, 1), fill=(0.2, 0.6, 0.9))
            p1 = doc.new_page(width=300, height=400)
            p1.insert_text((30, 60), "Page 2")
            doc.save(self.pdf_path)

    def test_mupdf_bridge_inspect_and_bgra_render(self):
        if not BRIDGE_DLL.is_file():
            self.skipTest("leaflet_mupdf_path.dll not built")
        mupdf_dir = str(Path(pymupdf.__file__).parent)
        os.add_dll_directory(mupdf_dir)
        lib = ctypes.WinDLL(str(BRIDGE_DLL))
        lib.leaflet_pdf_inspect.argtypes = [
            ctypes.c_char_p,
            ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(ctypes.c_double),
            ctypes.c_int,
            ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(ctypes.c_int),
        ]
        lib.leaflet_pdf_inspect.restype = ctypes.c_int
        lib.leaflet_pdf_render_bgra.argtypes = [
            ctypes.c_char_p,
            ctypes.c_int,
            ctypes.c_float,
            ctypes.c_int,
            ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(ctypes.c_void_p),
        ]
        lib.leaflet_pdf_render_bgra.restype = ctypes.c_int
        lib.leaflet_pdf_render_overprint_bgra.argtypes = [
            ctypes.c_char_p,
            ctypes.c_int,
            ctypes.c_float,
            ctypes.c_int,
            ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(ctypes.c_void_p),
        ]
        lib.leaflet_pdf_render_overprint_bgra.restype = ctypes.c_int
        lib.leaflet_pdf_render_clip_bgra.argtypes = [
            ctypes.c_char_p,
            ctypes.c_int,
            ctypes.c_float,
            ctypes.c_float,
            ctypes.c_float,
            ctypes.c_float,
            ctypes.c_float,
            ctypes.c_int,
            ctypes.POINTER(ctypes.c_float),
            ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(ctypes.c_void_p),
        ]
        lib.leaflet_pdf_render_clip_bgra.restype = ctypes.c_int
        lib.leaflet_pdf_search_page.argtypes = [
            ctypes.c_char_p,
            ctypes.c_int,
            ctypes.c_char_p,
            ctypes.POINTER(ctypes.c_float),
            ctypes.c_int,
            ctypes.POINTER(ctypes.c_int),
        ]
        lib.leaflet_pdf_search_page.restype = ctypes.c_int
        lib.leaflet_pdf_select_text.argtypes = [
            ctypes.c_char_p,
            ctypes.c_int,
            ctypes.c_float,
            ctypes.c_float,
            ctypes.c_float,
            ctypes.c_float,
            ctypes.POINTER(ctypes.c_float),
            ctypes.c_int,
            ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(ctypes.c_void_p),
        ]
        lib.leaflet_pdf_select_text.restype = ctypes.c_int
        lib.leaflet_pdf_outline.argtypes = [
            ctypes.c_char_p,
            ctypes.POINTER(ctypes.c_void_p),
        ]
        lib.leaflet_pdf_outline.restype = ctypes.c_int
        lib.leaflet_pdf_free.argtypes = [ctypes.c_void_p]

        count = ctypes.c_int()
        is_cmyk = ctypes.c_int()
        needs_pw = ctypes.c_int()
        sizes = (ctypes.c_double * 8)()
        ok = lib.leaflet_pdf_inspect(
            str(self.pdf_path).encode("utf-8"),
            ctypes.byref(count),
            sizes,
            4,
            ctypes.byref(is_cmyk),
            ctypes.byref(needs_pw),
        )
        self.assertEqual(ok, 1)
        self.assertEqual(count.value, 2)
        self.assertEqual(needs_pw.value, 0)
        self.assertEqual(is_cmyk.value, 0)
        self.assertAlmostEqual(sizes[0], 420.0, delta=0.5)
        self.assertAlmostEqual(sizes[1], 580.0, delta=0.5)
        self.assertAlmostEqual(sizes[2], 300.0, delta=0.5)
        self.assertAlmostEqual(sizes[3], 400.0, delta=0.5)

        w, h, stride = ctypes.c_int(), ctypes.c_int(), ctypes.c_int()
        pixels = ctypes.c_void_p()
        ok = lib.leaflet_pdf_render_bgra(
            str(self.pdf_path).encode("utf-8"),
            0,
            ctypes.c_float(0.5),
            512,
            ctypes.byref(w),
            ctypes.byref(h),
            ctypes.byref(stride),
            ctypes.byref(pixels),
        )
        try:
            self.assertEqual(ok, 1)
            self.assertEqual((w.value, h.value), (210, 290))
            self.assertEqual(stride.value, w.value * 4)
            self.assertTrue(pixels.value)
        finally:
            if pixels.value:
                lib.leaflet_pdf_free(pixels)

        ow, oh, ostride = ctypes.c_int(), ctypes.c_int(), ctypes.c_int()
        opixels = ctypes.c_void_p()
        ok = lib.leaflet_pdf_render_overprint_bgra(
            str(self.pdf_path).encode("utf-8"),
            0,
            ctypes.c_float(0.5),
            512,
            ctypes.byref(ow),
            ctypes.byref(oh),
            ctypes.byref(ostride),
            ctypes.byref(opixels),
        )
        try:
            self.assertEqual(ok, 1)
            self.assertEqual((ow.value, oh.value), (210, 290))
            self.assertEqual(ostride.value, ow.value * 4)
            self.assertTrue(opixels.value)
        finally:
            if opixels.value:
                lib.leaflet_pdf_free(opixels)

        # Clipped high-DPI CPU render at 16x zoom stays crisp on sub-region
        actual = (ctypes.c_float * 4)()
        cw, ch, cstride = ctypes.c_int(), ctypes.c_int(), ctypes.c_int()
        cpixels = ctypes.c_void_p()
        ok = lib.leaflet_pdf_render_clip_bgra(
            str(self.pdf_path).encode("utf-8"),
            0,
            ctypes.c_float(16.0),
            ctypes.c_float(40.0),
            ctypes.c_float(70.0),
            ctypes.c_float(120.0),
            ctypes.c_float(150.0),
            2048,
            actual,
            ctypes.byref(cw),
            ctypes.byref(ch),
            ctypes.byref(cstride),
            ctypes.byref(cpixels),
        )
        try:
            self.assertEqual(ok, 1)
            self.assertGreaterEqual(cw.value, 1200)
            self.assertGreaterEqual(ch.value, 1200)
            self.assertEqual(cstride.value, cw.value * 4)
            self.assertTrue(cpixels.value)
            self.assertAlmostEqual(actual[0], 40.0, delta=0.25)
            self.assertAlmostEqual(actual[1], 70.0, delta=0.25)
            self.assertAlmostEqual(actual[2], 120.0, delta=0.25)
            self.assertAlmostEqual(actual[3], 150.0, delta=0.25)
        finally:
            if cpixels.value:
                lib.leaflet_pdf_free(cpixels)

        # Search page 0 for "Native Qt"
        hit_buf = (ctypes.c_float * (16 * 4))()
        hit_count = ctypes.c_int()
        ok = lib.leaflet_pdf_search_page(
            str(self.pdf_path).encode("utf-8"),
            0,
            b"Native Qt",
            hit_buf,
            16,
            ctypes.byref(hit_count),
        )
        self.assertEqual(ok, 1)
        self.assertGreaterEqual(hit_count.value, 1)
        self.assertLess(hit_buf[0], hit_buf[2])
        self.assertLess(hit_buf[1], hit_buf[3])

        # Select text across the line inserted around (40, 80)
        sel_buf = (ctypes.c_float * (16 * 4))()
        sel_count = ctypes.c_int()
        sel_text_ptr = ctypes.c_void_p()
        ok = lib.leaflet_pdf_select_text(
            str(self.pdf_path).encode("utf-8"),
            0,
            ctypes.c_float(hit_buf[0]),
            ctypes.c_float((hit_buf[1] + hit_buf[3]) * 0.5),
            ctypes.c_float(hit_buf[2] + 80.0),
            ctypes.c_float((hit_buf[1] + hit_buf[3]) * 0.5),
            sel_buf,
            16,
            ctypes.byref(sel_count),
            ctypes.byref(sel_text_ptr),
        )
        try:
            self.assertEqual(ok, 1)
            self.assertGreaterEqual(sel_count.value, 1)
            self.assertTrue(sel_text_ptr.value)
            selected = ctypes.string_at(sel_text_ptr.value).decode("utf-8")
            self.assertIn("Native Qt", selected)
        finally:
            if sel_text_ptr.value:
                lib.leaflet_pdf_free(sel_text_ptr)

        # Outline with Korean entries
        toc_pdf = Path(self.folder.name) / "toc.pdf"
        with pymupdf.open(self.pdf_path) as doc:
            doc.set_toc([[1, "서론", 1], [2, "세부", 2]])
            doc.save(toc_pdf)
        toc_ptr = ctypes.c_void_p()
        ok = lib.leaflet_pdf_outline(
            str(toc_pdf).encode("utf-8"),
            ctypes.byref(toc_ptr),
        )
        try:
            self.assertEqual(ok, 1)
            self.assertTrue(toc_ptr.value)
            toc = json.loads(ctypes.string_at(toc_ptr.value).decode("utf-8"))
            self.assertEqual(len(toc), 2)
            self.assertEqual(toc[0]["level"], 1)
            self.assertEqual(toc[0]["title"], "서론")
            self.assertEqual(toc[0]["page"], 0)
            self.assertEqual(toc[1]["level"], 2)
            self.assertEqual(toc[1]["title"], "세부")
            self.assertEqual(toc[1]["page"], 1)
        finally:
            if toc_ptr.value:
                lib.leaflet_pdf_free(toc_ptr)

    def test_external_inspector_receives_samples_and_exits_on_pipe_close(self):
        if not QT_SHELL_EXE.is_file():
            self.skipTest("leaflet-qt.exe not built")
        import time
        from ctypes import wintypes
        user = ctypes.WinDLL("user32")
        seen = []

        @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
        def inspect(hwnd, _):
            pid = wintypes.DWORD()
            user.GetWindowThreadProcessId(wintypes.HWND(hwnd), ctypes.byref(pid))
            if pid.value == proc.pid:
                title = ctypes.create_unicode_buffer(256)
                user.GetWindowTextW(wintypes.HWND(hwnd), title, len(title))
                if title.value.endswith("(2)"):
                    seen.append(title.value)
            return True

        env = os.environ.copy()
        env.pop("QT_QPA_PLATFORM", None)
        with subprocess.Popen([str(QT_SHELL_EXE), "--profile-inspector", str(os.getpid())],
                              env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE) as proc:
            try:
                packet = [1100, 7, 0, -1, ["DX12::draw_scene", 2, 1, 1010, 50, 50, 10, 7],
                          ["Dx12Canvas::paintEvent", 1, 0, 1000, 100, 50, 5, 7]]
                proc.stdin.write(json.dumps(packet).encode() + b"\n")
                proc.stdin.flush()
                deadline = time.monotonic() + 20
                while not seen and proc.poll() is None and time.monotonic() < deadline:
                    user.EnumWindows(inspect, 0)
                    time.sleep(.1)
                self.assertTrue(seen, "Inspector did not display both events")
                proc.stdin.close()
                self.assertEqual(proc.wait(timeout=10), 0)
            finally:
                if proc.poll() is None:
                    proc.kill()

    def test_external_inspector_handles_out_of_order_workers_and_nested_scopes(self):
        profile_cpp = (ROOT / "native" / "qt_shell" / "src" / "native_profile.cpp").read_text(encoding="utf-8")
        for token in (
            "setSortingEnabled(true)",
            "struct SortableItem",
            "kSortRole",
            "sortItems(sortCol, sortOrder)",
        ):
            self.assertIn(token, profile_cpp)
        if not QT_SHELL_EXE.is_file():
            self.skipTest("leaflet-qt.exe not built")
        import time
        from ctypes import wintypes
        user = ctypes.WinDLL("user32")
        seen = []

        @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
        def inspect(hwnd, _):
            pid = wintypes.DWORD()
            user.GetWindowThreadProcessId(wintypes.HWND(hwnd), ctypes.byref(pid))
            if pid.value == proc.pid:
                title = ctypes.create_unicode_buffer(256)
                user.GetWindowTextW(wintypes.HWND(hwnd), title, len(title))
                if title.value.endswith("(4)"):
                    seen.append(title.value)
            return True

        env = os.environ.copy()
        env.pop("QT_QPA_PLATFORM", None)
        with subprocess.Popen([str(QT_SHELL_EXE), "--profile-inspector", str(os.getpid())],
                              env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE) as proc:
            try:
                packet = [
                    1500, 7, 0, -1,
                    ["DX12::draw_scene", 2, 1, 1020, 40, 40, 10, 7],
                    ["Dx12Canvas::paintEvent", 1, 0, 1000, 100, 60, 15, 7],
                    ["장면 준비 · p.1", 10, 0, 900, 120, 120, 0, 0, "CPU Worker #0"],
                    ["orphan_child", 11, 9999, 1050, 20, 20, 5, 7],
                ]
                proc.stdin.write(json.dumps(packet).encode() + b"\n")
                proc.stdin.flush()
                deadline = time.monotonic() + 20
                while not seen and proc.poll() is None and time.monotonic() < deadline:
                    user.EnumWindows(inspect, 0)
                    time.sleep(.1)
                self.assertTrue(seen, "Inspector did not process all 4 events cleanly")
                proc.stdin.close()
                self.assertEqual(proc.wait(timeout=10), 0)
            finally:
                if proc.poll() is None:
                    proc.kill()

    def test_raster_worker_renders_concurrently_and_exits_on_eof(self):
        if not QT_SHELL_EXE.is_file():
            self.skipTest("leaflet-qt.exe not built")
        magic = 0x4C525731
        path_bytes = str(self.pdf_path).encode("utf-8")
        worker_env = dict(
            os.environ,
            LEAFLET_NATIVE_BIN=str(NATIVE_BIN),
            LEAFLET_MUPDF_DIR=str(Path(pymupdf.__file__).parent),
        )
        procs = []
        try:
            for page in (0, 1):
                proc = subprocess.Popen(
                    [str(QT_SHELL_EXE), "--raster-worker"],
                    env=worker_env,
                    stdin=subprocess.PIPE,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                )
                req = struct.pack(
                    "<IIiifIffffII",
                    magic, 0, page, 512, 1.0, 0,
                    0.0, 0.0, 0.0, 0.0,
                    len(path_bytes), 0,
                )
                proc.stdin.write(req + path_bytes)
                proc.stdin.flush()
                procs.append((page, proc))

            for page, proc in procs:
                hdr = proc.stdout.read(56)
                self.assertEqual(len(hdr), 56, f"Short header for page {page}")
                resp_magic, ok, w, h, _l, _t, _r, _b, wall_us, _cpu_us, pixel_bytes, _res = (
                    struct.unpack("<IIiiffffqqII", hdr)
                )
                self.assertEqual(resp_magic, magic)
                self.assertEqual(ok, 1)
                self.assertGreater(w, 0)
                self.assertGreater(h, 0)
                self.assertEqual(pixel_bytes, w * h * 4)
                self.assertGreater(wall_us, 0)
                pixels = proc.stdout.read(pixel_bytes)
                self.assertEqual(len(pixels), pixel_bytes)
                proc.stdin.close()
                self.assertEqual(proc.wait(timeout=10), 0)
        finally:
            for _page, proc in procs:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait(timeout=5)

    def test_banded_clip_render_matches_full_page_without_seams(self):
        if not QT_SHELL_EXE.is_file():
            self.skipTest("leaflet-qt.exe not built")
        import math
        magic = 0x4C525731
        path_bytes = str(self.pdf_path).encode("utf-8")
        pw, ph = 420.0, 580.0
        scale = 1.5
        max_dim = 2048
        eff_scale = min(scale, max_dim / max(pw, ph), math.sqrt(16000000.0 / (pw * ph)))
        full_w = max(1, math.ceil(pw * eff_scale))
        full_h = max(1, math.ceil(ph * eff_scale))

        def rpc(proc, kind, clip=(0.0, 0.0, 0.0, 0.0)):
            req = struct.pack(
                "<IIiifIffffII",
                magic, kind, 0, max_dim, float(eff_scale), 0,
                clip[0], clip[1], clip[2], clip[3],
                len(path_bytes), 0,
            )
            proc.stdin.write(req + path_bytes)
            proc.stdin.flush()
            hdr = proc.stdout.read(56)
            self.assertEqual(len(hdr), 56)
            resp_magic, ok, w, h, al, at, ar, ab, _wall, _cpu, pbytes, _res = (
                struct.unpack("<IIiiffffqqII", hdr)
            )
            self.assertEqual(resp_magic, magic)
            self.assertEqual(ok, 1)
            pixels = proc.stdout.read(pbytes)
            self.assertEqual(len(pixels), pbytes)
            return w, h, (al, at, ar, ab), pixels

        worker_env = dict(
            os.environ,
            LEAFLET_NATIVE_BIN=str(NATIVE_BIN),
            LEAFLET_MUPDF_DIR=str(Path(pymupdf.__file__).parent),
        )
        proc = subprocess.Popen(
            [str(QT_SHELL_EXE), "--raster-worker"],
            env=worker_env,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
        try:
            fw, fh, _frect, full_px = rpc(proc, 0)
            self.assertEqual((fw, fh), (full_w, full_h))
            stitched = bytearray(full_w * full_h * 4)
            covered_rows = set()
            bands = 4
            for b in range(bands):
                y0 = (full_h * b) // bands
                y1 = (full_h * (b + 1)) // bands
                cy0 = 0.0 if b == 0 else (y0 + 0.25) / eff_scale
                cy1 = ph if b == bands - 1 else (y1 - 0.25) / eff_scale
                bw, bh, (_al, at, _ar, _ab), bpx = rpc(proc, 1, (0.0, cy0, pw, cy1))
                self.assertEqual(bw, full_w)
                dst_y = max(0, min(full_h, round(at * eff_scale)))
                self.assertEqual(dst_y, y0, f"band {b} start mismatch")
                self.assertEqual(dst_y + bh, y1, f"band {b} end mismatch")
                row_bytes = full_w * 4
                for r in range(bh):
                    dst_row = dst_y + r
                    covered_rows.add(dst_row)
                    stitched[dst_row * row_bytes:(dst_row + 1) * row_bytes] = (
                        bpx[r * row_bytes:(r + 1) * row_bytes]
                    )
            self.assertEqual(len(covered_rows), full_h)
            max_diff = max(abs(a - b) for a, b in zip(full_px, stitched))
            self.assertLessEqual(max_diff, 2, f"band seam max diff {max_diff}")
            proc.stdin.close()
            self.assertEqual(proc.wait(timeout=10), 0)
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=5)

    def test_native_qt_exe_has_no_python_or_pyqt_imports_and_smoke_renders(self):
        if not QT_SHELL_EXE.is_file():
            self.skipTest("leaflet-qt.exe not built")
        imports = _pe_imported_dlls(QT_SHELL_EXE)
        self.assertTrue(any(name.startswith("qt6") for name in imports), imports)
        self.assertFalse(any("python" in name or "pyqt" in name for name in imports), imports)

        env = dict(
            os.environ,
            LEAFLET_NATIVE_BIN=str(NATIVE_BIN),
            LEAFLET_MUPDF_DIR=str(Path(pymupdf.__file__).parent),
        )
        env.pop("QT_QPA_PLATFORM", None)
        res = subprocess.run(
            [str(QT_SHELL_EXE), "--smoke", str(self.pdf_path)],
            env=env,
            capture_output=True,
            text=True,
            timeout=20,
        )
        self.assertEqual(res.returncode, 0, res.stderr or res.stdout)
        payload = json.loads(res.stdout.strip().splitlines()[-1])
        self.assertTrue(payload["ok"], payload)
        self.assertEqual(payload["pages"], 2)
        self.assertTrue(payload["backend"])
        self.assertTrue(payload.get("gpu_scene"), payload)
        self.assertEqual(payload.get("fallback_reason", ""), "", payload)

    def test_run_py_native_qt_flag_launches_shell_smoke(self):
        if not QT_SHELL_EXE.is_file():
            self.skipTest("leaflet-qt.exe not built")
        env = dict(os.environ)
        env.pop("QT_QPA_PLATFORM", None)
        venv_py = ROOT / ".venv" / "Scripts" / "python.exe"
        py_exe = str(venv_py) if venv_py.is_file() else sys.executable
        for launcher in ("run.py", "run.pyw", "run_profile.pyw"):
            for extra_args in ([], ["--native-qt"]):
                with self.subTest(launcher=launcher, extra_args=extra_args):
                    res = subprocess.run(
                        [py_exe, str(ROOT / launcher), *extra_args, "--smoke", str(self.pdf_path)],
                        env=env,
                        capture_output=True,
                        text=True,
                        timeout=30,
                    )
                    self.assertEqual(res.returncode, 0, res.stderr or res.stdout)
                    payload = json.loads(res.stdout.strip().splitlines()[-1])
                    self.assertTrue(payload["ok"], payload)
                    self.assertEqual(payload["pages"], 2)

    def test_native_qt_smoke_cpu_mode_and_image_pdf(self):
        if not QT_SHELL_EXE.is_file():
            self.skipTest("leaflet-qt.exe not built")

        img_pdf = Path(self.folder.name) / "packed_image.pdf"
        pix = pymupdf.Pixmap(pymupdf.csRGB, pymupdf.IRect(0, 0, 256, 256), False)
        pix.clear_with(180)
        with pymupdf.open() as doc:
            page = doc.new_page(width=420, height=580)
            page.insert_image((40, 80, 296, 336), pixmap=pix)
            doc.save(img_pdf)

        base_env = dict(
            os.environ,
            LEAFLET_NATIVE_BIN=str(NATIVE_BIN),
            LEAFLET_MUPDF_DIR=str(Path(pymupdf.__file__).parent),
        )
        base_env.pop("QT_QPA_PLATFORM", None)
        res_gpu = subprocess.run(
            [str(QT_SHELL_EXE), "--smoke", str(img_pdf)],
            env=base_env,
            capture_output=True,
            text=True,
            timeout=20,
        )
        self.assertEqual(res_gpu.returncode, 0, res_gpu.stderr or res_gpu.stdout)
        gpu_payload = json.loads(res_gpu.stdout.strip().splitlines()[-1])
        self.assertTrue(gpu_payload["ok"], gpu_payload)
        self.assertTrue(gpu_payload.get("gpu_scene"), gpu_payload)
        self.assertEqual(gpu_payload.get("fallback_reason", ""), "", gpu_payload)

        cpu_env = dict(base_env, LEAFLET_RENDER_BACKEND="cpu")
        res_cpu = subprocess.run(
            [str(QT_SHELL_EXE), "--smoke", str(self.pdf_path)],
            env=cpu_env,
            capture_output=True,
            text=True,
            timeout=20,
        )
        self.assertEqual(res_cpu.returncode, 0, res_cpu.stderr or res_cpu.stdout)
        cpu_payload = json.loads(res_cpu.stdout.strip().splitlines()[-1])
        self.assertTrue(cpu_payload["ok"], cpu_payload)
        self.assertEqual(cpu_payload.get("backend"), "CPU", cpu_payload)
        self.assertFalse(cpu_payload.get("gpu_scene"), cpu_payload)

    def test_exe_embeds_group_icon_and_version_info(self):
        if not QT_SHELL_EXE.is_file():
            self.skipTest("leaflet-qt.exe not built")
        import pefile
        from pdfeditor.meta import APP_VERSION
        pe = pefile.PE(str(QT_SHELL_EXE))
        try:
            res_types = {e.id for e in pe.DIRECTORY_ENTRY_RESOURCE.entries if e.id is not None}
            # RT_GROUP_ICON = 14, RT_VERSION = 16
            self.assertIn(14, res_types, "Missing RT_GROUP_ICON resource in leaflet-qt.exe")
            self.assertIn(16, res_types, "Missing RT_VERSION resource in leaflet-qt.exe")
            info = pe.VS_FIXEDFILEINFO[0]
            ver = f"{info.FileVersionMS >> 16}.{info.FileVersionMS & 65535}.{info.FileVersionLS >> 16}"
            self.assertEqual(ver, APP_VERSION)
        finally:
            pe.close()

    def test_encrypted_pdf_auth_and_raster_worker(self):
        if not QT_SHELL_EXE.is_file() or not BRIDGE_DLL.is_file():
            self.skipTest("native binaries not built")
        enc_pdf = Path(self.folder.name) / "protected.pdf"
        with pymupdf.open() as doc:
            page = doc.new_page(width=300, height=400)
            page.insert_text((30, 80), "Secret Page")
            doc.save(enc_pdf, encryption=pymupdf.PDF_ENCRYPT_AES_256, user_pw="pass123", owner_pw="owner123")

        mupdf_dir = str(Path(pymupdf.__file__).parent)
        os.add_dll_directory(mupdf_dir)
        lib = ctypes.WinDLL(str(BRIDGE_DLL))
        lib.leaflet_pdf_inspect.argtypes = [
            ctypes.c_char_p, ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_double),
            ctypes.c_int, ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int),
        ]
        lib.leaflet_pdf_inspect.restype = ctypes.c_int
        lib.leaflet_pdf_authenticate.argtypes = [ctypes.c_char_p, ctypes.c_char_p]
        lib.leaflet_pdf_authenticate.restype = ctypes.c_int

        cnt, cmyk, needs_pw = ctypes.c_int(), ctypes.c_int(), ctypes.c_int()
        sizes = (ctypes.c_double * 4)()
        self.assertEqual(lib.leaflet_pdf_inspect(str(enc_pdf).encode("utf-8"), ctypes.byref(cnt), sizes, 2, ctypes.byref(cmyk), ctypes.byref(needs_pw)), 1)
        self.assertEqual(needs_pw.value, 1)
        self.assertEqual(lib.leaflet_pdf_authenticate(str(enc_pdf).encode("utf-8"), b"wrong"), 0)
        self.assertEqual(lib.leaflet_pdf_authenticate(str(enc_pdf).encode("utf-8"), b"pass123"), 1)
        self.assertEqual(lib.leaflet_pdf_inspect(str(enc_pdf).encode("utf-8"), ctypes.byref(cnt), sizes, 2, ctypes.byref(cmyk), ctypes.byref(needs_pw)), 1)
        self.assertEqual(needs_pw.value, 0)
        self.assertEqual(cnt.value, 1)

        magic = 0x4C525731
        path_bytes = str(enc_pdf).encode("utf-8")
        pw_bytes = b"pass123"
        worker_env = dict(os.environ, LEAFLET_NATIVE_BIN=str(NATIVE_BIN), LEAFLET_MUPDF_DIR=mupdf_dir)
        proc = subprocess.Popen(
            [str(QT_SHELL_EXE), "--raster-worker"],
            env=worker_env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
        try:
            req = struct.pack(
                "<IIiifIffffII",
                magic, 0, 0, 512, 1.0, 0, 0.0, 0.0, 0.0, 0.0, len(path_bytes), len(pw_bytes),
            )
            proc.stdin.write(req + path_bytes + pw_bytes)
            proc.stdin.flush()
            hdr = proc.stdout.read(56)
            self.assertEqual(len(hdr), 56)
            resp_magic, ok, w, h, _l, _t, _r, _b, _wall, _cpu, pbytes, _res = struct.unpack("<IIiiffffqqII", hdr)
            self.assertEqual(resp_magic, magic)
            self.assertEqual(ok, 1)
            self.assertGreater(w, 0)
            self.assertGreater(h, 0)
            self.assertEqual(len(proc.stdout.read(pbytes)), pbytes)
            proc.stdin.close()
            self.assertEqual(proc.wait(timeout=10), 0)
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=5)

    def test_mupdf_bridge_links_word_reading_order_and_annots(self):
        if not BRIDGE_DLL.is_file():
            self.skipTest("leaflet_mupdf_path.dll not built")
        pdf = Path(self.folder.name) / "wave2a.pdf"
        with pymupdf.open() as doc:
            doc.new_page(width=600, height=800)
            doc.new_page(width=600, height=800)
            doc[1].insert_text((50, 80), "Target Page")
            p0 = doc[0]
            p0.insert_text((50, 80), "Hello Leaflet World")
            p0.insert_text((360, 80), "Right Column")
            p0.insert_text((50, 110), "Second line")
            p0.insert_link({"kind": pymupdf.LINK_GOTO, "from": pymupdf.Rect(50, 140, 180, 160), "page": 1})
            p0.insert_link({"kind": pymupdf.LINK_URI, "from": pymupdf.Rect(50, 180, 220, 200), "uri": "https://example.com"})
            hl_rect = p0.search_for("Leaflet")[0]
            p0.add_highlight_annot(hl_rect)
            note = p0.add_text_annot((250, 220), "Sticky memo")
            note.update()
            doc.save(pdf)

        mupdf_dir = str(Path(pymupdf.__file__).parent)
        os.add_dll_directory(mupdf_dir)
        lib = ctypes.WinDLL(str(BRIDGE_DLL))
        lib.leaflet_pdf_free.argtypes = [ctypes.c_void_p]
        lib.leaflet_pdf_page_links.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.POINTER(ctypes.c_void_p)]
        lib.leaflet_pdf_page_links.restype = ctypes.c_int
        lib.leaflet_pdf_word_at.argtypes = [
            ctypes.c_char_p, ctypes.c_int, ctypes.c_float, ctypes.c_float,
            ctypes.POINTER(ctypes.c_float), ctypes.POINTER(ctypes.c_void_p),
        ]
        lib.leaflet_pdf_word_at.restype = ctypes.c_int
        lib.leaflet_pdf_reading_order_text.argtypes = [
            ctypes.c_char_p, ctypes.c_int,
            ctypes.c_float, ctypes.c_float, ctypes.c_float, ctypes.c_float,
            ctypes.POINTER(ctypes.c_void_p),
        ]
        lib.leaflet_pdf_reading_order_text.restype = ctypes.c_int
        lib.leaflet_pdf_page_annots.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.POINTER(ctypes.c_void_p)]
        lib.leaflet_pdf_page_annots.restype = ctypes.c_int

        def take_str(ptr):
            try:
                return ctypes.string_at(ptr).decode("utf-8") if ptr.value else ""
            finally:
                if ptr.value:
                    lib.leaflet_pdf_free(ptr)

        path_b = str(pdf).encode("utf-8")
        # Links
        out_p = ctypes.c_void_p()
        self.assertEqual(lib.leaflet_pdf_page_links(path_b, 0, ctypes.byref(out_p)), 1)
        links = json.loads(take_str(out_p))
        self.assertEqual(len(links), 2)
        self.assertTrue(any((not l["external"]) and l["page"] == 1 for l in links), links)
        self.assertTrue(any(l["external"] and l["uri"] == "https://example.com" for l in links), links)

        # Double-click word hit
        cx, cy = (hl_rect.x0 + hl_rect.x1) / 2.0, (hl_rect.y0 + hl_rect.y1) / 2.0
        out_rect = (ctypes.c_float * 4)()
        out_p = ctypes.c_void_p()
        self.assertEqual(lib.leaflet_pdf_word_at(path_b, 0, cx, cy, out_rect, ctypes.byref(out_p)), 1)
        self.assertEqual(take_str(out_p), "Leaflet")

        # Reading order copy (whole page column-major)
        out_p = ctypes.c_void_p()
        self.assertEqual(lib.leaflet_pdf_reading_order_text(path_b, 0, 0.0, 0.0, 0.0, 0.0, ctypes.byref(out_p)), 1)
        ordered = take_str(out_p)
        self.assertLess(ordered.index("Second line"), ordered.index("Right Column"), ordered)

        # Annotations
        out_p = ctypes.c_void_p()
        self.assertEqual(lib.leaflet_pdf_page_annots(path_b, 0, ctypes.byref(out_p)), 1)
        annots = json.loads(take_str(out_p))
        types = {a["type"] for a in annots}
        self.assertIn("highlight", types, annots)
        self.assertIn("note", types, annots)
        self.assertTrue(any(a["type"] == "note" and a["contents"] == "Sticky memo" for a in annots), annots)

    def test_qt_shell_excludes_unused_dxc_compiler_dlls(self):
        out_dir = QT_SHELL_EXE.parent
        if not QT_SHELL_EXE.is_file():
            self.skipTest("leaflet-qt.exe not built")
        self.assertFalse((out_dir / "dxcompiler.dll").exists(), "dxcompiler.dll should not be deployed")
        self.assertFalse((out_dir / "dxil.dll").exists(), "dxil.dll should not be deployed")

    def test_pan_zoom_smoke_and_sharp_request_after_end_frame(self):
        d2d_api_cpp = (ROOT / "native" / "qt_shell" / "src" / "d2d_api.cpp").read_text(encoding="utf-8")
        dx12_cpp = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.cpp").read_text(encoding="utf-8")
        self.assertIn("spdf_d2d_draw_scene_preview", d2d_api_cpp)
        self.assertIn("spdf_d2d_retain_scene_overview", d2d_api_cpp)
        paint_start = dx12_cpp.index("void Dx12Canvas::paintEvent(")
        paint_body = dx12_cpp[paint_start:]
        end_frame_idx = paint_body.index("api.end_frame(surface_);")
        req_sharp_idx = paint_body.index("api.request_sharp(")
        self.assertGreater(
            req_sharp_idx, end_frame_idx,
            "api.request_sharp must run after api.end_frame(surface_) when drawing_ is false",
        )
        draw_partial_idx = paint_body.index("api.draw_sharp_partial(")
        draw_motion_idx = paint_body.index("api.draw_scene_motion(")
        self.assertGreater(
            draw_partial_idx, draw_motion_idx,
            "api.draw_sharp_partial must overlay after draw_scene_motion, never skip it",
        )
        if not QT_SHELL_EXE.is_file():
            self.skipTest("leaflet-qt.exe not built")
        pdf = self.pdf_path
        env = dict(
            os.environ,
            LEAFLET_NATIVE_BIN=str(NATIVE_BIN),
            LEAFLET_MUPDF_DIR=str(Path(pymupdf.__file__).parent),
        )
        env.pop("QT_QPA_PLATFORM", None)
        proc = subprocess.run(
            [str(QT_SHELL_EXE), "--smoke-pan-zoom", str(pdf)],
            env=env,
            capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=30,
        )
        self.assertEqual(proc.returncode, 0, f"stderr={proc.stderr}\nstdout={proc.stdout}")
        payload = json.loads(proc.stdout.strip().splitlines()[-1])
        self.assertTrue(payload.get("ok"), payload)
        self.assertTrue(payload.get("gpu_scene"), payload)
        hr = int(payload.get("sharp_request_hr", -1))
        self.assertNotEqual(hr, -2147024809, f"request_sharp returned E_INVALIDARG: {payload}")
        self.assertGreaterEqual(hr, 0, f"request_sharp failed: {payload}")

    def test_qa_launch_bypasses_disk_caches(self):
        main_cpp = (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")
        home_cpp = (ROOT / "native" / "qt_shell" / "src" / "home_page.cpp").read_text(encoding="utf-8")
        dev_startup = (ROOT / "pdfeditor" / "dev_startup.py").read_text(encoding="utf-8")
        self.assertIn(
            'smokeMode_ || embeddedMode_ || !qEnvironmentVariableIsEmpty("LEAFLET_QA_VERSION")',
            main_cpp,
        )
        self.assertIn(
            'qaNoDiskCache = !qEnvironmentVariableIsEmpty("LEAFLET_QA_VERSION")',
            home_cpp,
        )
        self.assertIn('env.setdefault("LEAFLET_DIRECT_STORAGE", "0")', dev_startup)

    def test_battery_saver_mode_override_smoke(self):
        if not QT_SHELL_EXE.is_file():
            self.skipTest("leaflet-qt.exe not built")
        pdf = self.pdf_path
        for override, expected in (("1", True), ("0", False)):
            env = dict(
                os.environ,
                LEAFLET_NATIVE_BIN=str(NATIVE_BIN),
                LEAFLET_MUPDF_DIR=str(Path(pymupdf.__file__).parent),
                LEAFLET_POWER_SAVER=override,
            )
            env.pop("QT_QPA_PLATFORM", None)
            proc = subprocess.run(
                [str(QT_SHELL_EXE), "--smoke", str(pdf)],
                env=env,
                capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=30,
            )
            self.assertEqual(proc.returncode, 0, f"override={override} stderr={proc.stderr}\nstdout={proc.stdout}")
            payload = json.loads(proc.stdout.strip().splitlines()[-1])
            self.assertTrue(payload.get("ok"), payload)
            self.assertIs(payload.get("powerSaver"), expected, payload)
            self.assertGreaterEqual(int(payload.get("pages", 0)), 1, payload)

    def test_metered_connection_skips_auto_update_check(self):
        main_cpp = (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")
        self.assertIn("QNetworkInformation::Feature::Metered", main_cpp)
        self.assertIn("info->isMetered()", main_cpp)
        sched_start = main_cpp.index("void MainWindow::scheduleAutoUpdateCheck()")
        sched_end = main_cpp.index("void MainWindow::checkForUpdates(bool silent)")
        sched_body = main_cpp[sched_start:sched_end]
        self.assertIn("if (leafletIsMeteredConnection()) return;", sched_body)
        chk_end = main_cpp.index("void MainWindow::presentUpdateDialog(")
        chk_body = main_cpp[sched_end:chk_end]
        self.assertIn("if (silent && leafletIsMeteredConnection()) return;", chk_body)
        self.assertIn("if (leafletIsMeteredConnection()) return;", chk_body[chk_body.index("connect(reply"):])
        if not QT_SHELL_EXE.is_file():
            self.skipTest("leaflet-qt.exe not built")
        pdf = self.pdf_path
        for override, expected in (("1", True), ("0", False)):
            env = dict(
                os.environ,
                LEAFLET_NATIVE_BIN=str(NATIVE_BIN),
                LEAFLET_MUPDF_DIR=str(Path(pymupdf.__file__).parent),
                LEAFLET_METERED_CONNECTION=override,
            )
            env.pop("QT_QPA_PLATFORM", None)
            proc = subprocess.run(
                [str(QT_SHELL_EXE), "--smoke", str(pdf)],
                env=env,
                capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=30,
            )
            self.assertEqual(proc.returncode, 0, f"override={override} stderr={proc.stderr}\nstdout={proc.stdout}")
            payload = json.loads(proc.stdout.strip().splitlines()[-1])
            self.assertTrue(payload.get("ok"), payload)
            self.assertIs(payload.get("meteredConnection"), expected, payload)

    def test_navigation_touchpad_tab_and_power_ui_polish(self):
        dx12_cpp = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.cpp").read_text(encoding="utf-8")
        main_cpp = (
            (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")
            + "\n"
            + (ROOT / "native" / "qt_shell" / "src" / "reader_tab.cpp").read_text(encoding="utf-8")
        )
        for token in (
            "QNativeGestureEvent",
            "Qt::ZoomNativeGesture",
            "event->pixelDelta()",
            "Qt::BackButton",
            "Qt::ForwardButton",
        ):
            self.assertIn(token, dx12_cpp)
        for token in (
            "navigateBackRequested",
            "navigateForwardRequested",
            "Qt::MiddleButton",
            "Qt::Key_Tab",
            "Qt::Key_Backtab",
            " · %1 · %2",
            "Windows 에너지 절약 모드",
            "Windows 전원 모드: 최고의 전원 효율성",
            "전원 상태: 전원 · 성능",
            "전원 상태: 배터리 · 성능",
            "statusZoomBox",
            "QAbstractSpinBox::NoButtons",
            "zoomStepOutBtn_",
            "zoomStepInBtn_",
            "RegisterPowerSettingNotification",
            'pageTotalLabel_->setText(QStringLiteral(" / %1 ").arg(pageCount));',
        ):
            self.assertIn(token, main_cpp)
        updater_cpp = (ROOT / "native" / "qt_shell" / "src" / "updater.cpp").read_text(encoding="utf-8")
        self.assertIn("데이터 요금제(종량제·테더링) 연결 중입니다", updater_cpp)
        self.assertNotIn("–%1 / %2", main_cpp)
        self.assertNotIn(" ~ %1 / %2 ", main_cpp)
        self.assertIn("overlapW * overlapH", dx12_cpp)
        close_start = main_cpp.index("void MainWindow::closeEvent(QCloseEvent* event)")
        close_end = main_cpp.index("void MainWindow::changeEvent(QEvent* event)", close_start)
        close_body = main_cpp[close_start:close_end]
        self.assertIn("saveReadingPosition", close_body)
        self.assertIn("state.tabs.clear();", close_body)
        self.assertIn("settings_.saveSession(state);", close_body)
        power_h = (ROOT / "native" / "d2d_renderer" / "power_mode.h").read_text(encoding="utf-8")
        self.assertIn("PowerGetEffectiveOverlayScheme", power_h)
        self.assertIn("0x961cc777u", power_h)
        self.assertIn("energy_saver", power_h)
        self.assertIn("efficiency_overlay", power_h)
        theme_cpp = (ROOT / "native" / "qt_shell" / "src" / "fluent_theme.cpp").read_text(encoding="utf-8")
        self.assertNotIn("border-bottom: 2px solid #8a8a8a", theme_cpp)
        self.assertNotIn("border-bottom: 2px solid #858585", theme_cpp)
        self.assertIn("QStatusBar QLineEdit, QStatusBar QSpinBox", theme_cpp)
        self.assertIn("min-height: 22px;", theme_cpp)
        self.assertIn("QLineEdit QToolButton", theme_cpp)
        self.assertIn("QWidget#searchBar > QToolButton", theme_cpp)
        self.assertIn("headerLayout->addStretch(1);", main_cpp)
        icons_cpp = (ROOT / "native" / "qt_shell" / "src" / "fluent_icons.cpp").read_text(encoding="utf-8")
        self.assertIn('"minus"', icons_cpp)
        self.assertIn('"plus"', icons_cpp)
        chrome_cpp = (ROOT / "native" / "qt_shell" / "src" / "window_chrome.cpp").read_text(encoding="utf-8")
        self.assertIn("class TabCloseButton", chrome_cpp)
        self.assertIn("tabCloseButton", chrome_cpp)

    def test_home_favorites_drag_reorder_wiring(self):
        settings_h = (ROOT / "native" / "qt_shell" / "src" / "settings_store.h").read_text(encoding="utf-8")
        settings_cpp = (ROOT / "native" / "qt_shell" / "src" / "settings_store.cpp").read_text(encoding="utf-8")
        home_cpp = (ROOT / "native" / "qt_shell" / "src" / "home_page.cpp").read_text(encoding="utf-8")
        main_cpp = (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")
        self.assertIn("void setFavorites(const QStringList& paths);", settings_h)
        self.assertIn("void SettingsStore::setFavorites(const QStringList& paths)", settings_cpp)
        for token in (
            "favList_->setReorderable(true);",
            "void orderChanged(const QStringList& paths);",
            "int dropRowForPos(const QPoint& pos) const",
            "Qt::ClosedHandCursor",
            "settings_->setFavorites(stored);",
        ):
            self.assertIn(token, home_cpp)
        fav_start = main_cpp.index("void MainWindow::rebuildFavMenu()")
        fav_end = main_cpp.index("QStringList paths = settings_.favorites();", fav_start)
        fav_body = main_cpp[fav_end:fav_end + 160]
        self.assertIn("std::reverse(paths.begin(), paths.end());", fav_body)

    def test_encrypted_pdf_gpu_rendering_and_encrypted_cache(self):
        import sqlite3
        import struct
        import tempfile

        mupdf_scene = (ROOT / "native" / "mupdf_scene.h").read_text(encoding="utf-8")
        mupdf_path = (ROOT / "native" / "mupdf_path.cpp").read_text(encoding="utf-8")
        scene_service_cpp = (ROOT / "native" / "qt_shell" / "src" / "scene_service.cpp").read_text(encoding="utf-8")
        main_cpp = (
            (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")
            + "\n"
            + (ROOT / "native" / "qt_shell" / "src" / "reader_tab.cpp").read_text(encoding="utf-8")
        )
        home_cpp = (ROOT / "native" / "qt_shell" / "src" / "home_page.cpp").read_text(encoding="utf-8")
        win_rs = (ROOT / "native" / "path_packer" / "src" / "bin" / "worker" / "windows.rs").read_text(encoding="utf-8")

        self.assertIn("leaflet_scene_open_with_password", mupdf_scene)
        self.assertIn("leaflet_pdf_is_encrypted", mupdf_path)
        self.assertIn("--pipe-service", scene_service_cpp)
        self.assertIn("LFEC\\x01\\0\\0\\0", win_rs)
        self.assertNotIn("if (wasEncrypted) {\n        canvas_->setCpuMode(true);", main_cpp.replace("\r\n", "\n"))
        self.assertIn("if (PdfBridge::instance().isEncrypted(renderPdfPath_))", main_cpp)
        self.assertIn("const bool encrypted = PdfBridge::instance().isEncrypted(p);", home_cpp)

        if not QT_SHELL_EXE.is_file():
            self.skipTest("leaflet-qt.exe not built")

        with tempfile.TemporaryDirectory(prefix="leaflet-enc-gpu-") as _td:
            temp_dir = Path(_td)
            secret_pw = "LeafletSecret#2026"
            marker = "CONFIDENTIAL_MARKER_948271"
            enc_pdf = temp_dir / "encrypted_gpu.pdf"
            doc = pymupdf.open()
            page = doc.new_page(width=400, height=400)
            page.draw_rect(pymupdf.Rect(40, 40, 360, 200), color=(0.1, 0.3, 0.7), fill=(0.9, 0.94, 1.0), width=2)
            page.insert_text((60, 120), marker, fontsize=16, color=(0, 0, 0))
            doc.save(
                str(enc_pdf),
                encryption=pymupdf.PDF_ENCRYPT_AES_256,
                user_pw=secret_pw,
                owner_pw="OwnerSecret#2026",
                permissions=pymupdf.PDF_PERM_PRINT,
            )
            doc.close()

            # 1. GPU direct rendering + zoom/pan smoke test with isolated TEMP/TMP.
            iso_temp = temp_dir / "iso_temp_enc"
            iso_temp.mkdir()
            env = dict(
                os.environ,
                LEAFLET_NATIVE_BIN=str(NATIVE_BIN),
                LEAFLET_MUPDF_DIR=str(Path(pymupdf.__file__).parent),
                LEAFLET_SMOKE_PASSWORD=secret_pw,
                TEMP=str(iso_temp),
                TMP=str(iso_temp),
            )
            env.pop("QT_QPA_PLATFORM", None)
            proc = subprocess.run(
                [str(QT_SHELL_EXE), "--smoke-pan-zoom", str(enc_pdf)],
                env=env,
                capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=30,
            )
            self.assertEqual(proc.returncode, 0, f"stderr={proc.stderr}\nstdout={proc.stdout}")
            payload = json.loads(proc.stdout.strip().splitlines()[-1])
            self.assertTrue(payload.get("ok"), payload)
            self.assertTrue(payload.get("dx12"), payload)
            self.assertTrue(payload.get("gpu_scene"), payload)
            self.assertGreaterEqual(int(payload.get("sharp_request_hr", -1)), 0, payload)

            forbidden_exts = {".req", ".lfsw", ".done", ".preview", ".resources", ".lanes"}
            for path in iso_temp.rglob("*"):
                if not path.is_file():
                    continue
                self.assertNotIn(path.suffix.lower(), forbidden_exts, f"Leaked IPC temp file: {path}")
                raw = path.read_bytes()
                self.assertNotIn(secret_pw.encode("utf-8"), raw, f"Password leaked in {path}")
                self.assertNotIn(marker.encode("utf-8"), raw, f"Plaintext marker leaked in {path}")

            # 2. Wrong password must fail cleanly without hanging.
            bad_env = dict(env, LEAFLET_SMOKE_PASSWORD="WrongPassword")
            bad_proc = subprocess.run(
                [str(QT_SHELL_EXE), "--smoke", str(enc_pdf)],
                env=bad_env,
                capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=20,
            )
            if bad_proc.returncode == 0:
                bad_payload = json.loads(bad_proc.stdout.strip().splitlines()[-1])
                self.assertFalse(bad_payload.get("ok"), bad_payload)

            # 3. Verify AES-256-GCM encrypted SQLite disk cache via --pipe-service.
            worker_exe = NATIVE_BIN / "leaflet-gpu-scene-worker.exe"
            cache_db = temp_dir / "enc_scene_cache.sqlite"
            cache_key = "a" * 64
            mupdf_dll = Path(pymupdf.__file__).parent / "mupdfcpp64.dll"
            bridge_dll = NATIVE_BIN / "leaflet_mupdf_path.dll"

            def query_pipe(seq: int, password: str) -> tuple[int, bytes]:
                argv = [
                    str(enc_pdf), "-",
                    "--bridge", str(bridge_dll),
                    "--mupdf", str(mupdf_dll),
                    "--expected-mupdf", pymupdf.mupdf_version,
                    "--page", "0",
                    "--scale", "1",
                    "--timeout", "20",
                    "--transfer-workers", "2",
                    "--cache-db", str(cache_db),
                    "--cache-limit", str(64 * 1024 * 1024),
                    "--disk-cache-key", cache_key,
                ]
                argv_bytes = "\0".join(argv).encode("utf-8")
                pw_bytes = password.encode("utf-8")
                req = struct.pack("<IIQII", 0x5053464C, 1, seq, len(argv_bytes), len(pw_bytes)) + argv_bytes + pw_bytes
                shutdown = struct.pack("<IIQII", 0x5053464C, 3, seq + 1, 0, 0)
                p = subprocess.Popen(
                    [str(worker_exe), "--pipe-service", str(os.getpid())],
                    stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                )
                stdout_all, stderr_all = p.communicate(req + shutdown, timeout=20)
                self.assertGreaterEqual(len(stdout_all), 24, f"rc={p.returncode} stderr={stderr_all!r}")
                magic, status, rseq, plen = struct.unpack("<IIQQ", stdout_all[:24])
                self.assertEqual(magic, 0x5253464C)
                self.assertEqual(rseq, seq)
                data = stdout_all[24:24 + plen]
                self.assertEqual(len(data), plen)
                return status, data

            # First call populates encrypted SQLite cache.
            status1, res1 = query_pipe(1, secret_pw)
            self.assertEqual(status1, 0, res1[:256])
            self.assertTrue(res1.startswith(b"LFSW\x01\0\0\0"))
            self.assertTrue(cache_db.is_file(), "Encrypted SQLite cache DB should be created")
            con = sqlite3.connect(str(cache_db))
            try:
                row = con.execute("SELECT data FROM scenes WHERE key=?", (cache_key,)).fetchone()
            finally:
                con.close()
            self.assertIsNotNone(row, "Expected encrypted scene row in SQLite cache")
            blob = row[0]
            self.assertTrue(blob.startswith(b"LFEC\x01\0\0\0"), f"Expected LFEC header, got {blob[:16]!r}")
            for forbidden in (b"LFDC", b"LFSC", marker.encode("utf-8"), secret_pw.encode("utf-8")):
                self.assertNotIn(forbidden, blob)

            # Second call with right password hits encrypted cache cleanly.
            status2, res2 = query_pipe(2, secret_pw)
            self.assertEqual(status2, 0, res2[:256])
            self.assertEqual(res2, res1)

            # Wrong password must fail cleanly (neither decrypting cache nor opening PDF).
            status3, res3 = query_pipe(3, "WrongPassword")
            self.assertNotEqual(status3, 0, "Wrong password must fail even when cache row exists")

    def test_mupdf_bridge_xycut_reading_order_and_annot_metadata(self):
        if not BRIDGE_DLL.is_file():
            self.skipTest("leaflet_mupdf_path.dll not built")
        import ctypes
        import json

        bridge = ctypes.CDLL(str(BRIDGE_DLL))
        bridge.leaflet_pdf_reading_order_text.argtypes = [
            ctypes.c_char_p, ctypes.c_int,
            ctypes.c_float, ctypes.c_float, ctypes.c_float, ctypes.c_float,
            ctypes.POINTER(ctypes.c_char_p),
        ]
        bridge.leaflet_pdf_reading_order_text.restype = ctypes.c_int
        bridge.leaflet_pdf_page_annots.argtypes = [
            ctypes.c_char_p, ctypes.c_int, ctypes.POINTER(ctypes.c_char_p),
        ]
        bridge.leaflet_pdf_page_annots.restype = ctypes.c_int
        bridge.leaflet_pdf_free.argtypes = [ctypes.c_void_p]
        bridge.leaflet_pdf_free.restype = None

        def read_order(pdf_file, page_idx, ax=0.0, ay=0.0, bx=0.0, by=0.0):
            out = ctypes.c_char_p()
            ok = bridge.leaflet_pdf_reading_order_text(
                str(pdf_file).encode("utf-8"), page_idx, ax, ay, bx, by, ctypes.byref(out)
            )
            if not ok or not out.value:
                if out:
                    bridge.leaflet_pdf_free(out)
                return ""
            try:
                return out.value.decode("utf-8")
            finally:
                bridge.leaflet_pdf_free(out)

        def page_annots(pdf_file, page_idx):
            out = ctypes.c_char_p()
            ok = bridge.leaflet_pdf_page_annots(
                str(pdf_file).encode("utf-8"), page_idx, ctypes.byref(out)
            )
            self.assertEqual(ok, 1)
            try:
                return json.loads(out.value.decode("utf-8"))
            finally:
                bridge.leaflet_pdf_free(out)

        with tempfile.TemporaryDirectory() as tmp:
            twocol_pdf = Path(tmp) / "twocol.pdf"
            with pymupdf.open() as doc:
                p = doc.new_page(width=595, height=842)
                p.insert_text((45, 70), "Full Width Paper Title Spanning Both Columns", fontsize=14)
                p.insert_text((45, 100), "Full width abstract line across the entire page width.", fontsize=10)
                p.insert_text((45, 150), "LEFT_ONE alpha beta", fontsize=10)
                p.insert_text((320, 150), "RIGHT_ONE gamma delta", fontsize=10)
                p.insert_text((45, 175), "LEFT_TWO epsilon zeta", fontsize=10)
                p.insert_text((320, 175), "RIGHT_TWO eta theta", fontsize=10)
                p.insert_text((45, 200), "LEFT_THREE iota kappa", fontsize=10)
                p.insert_text((320, 200), "RIGHT_THREE lambda mu", fontsize=10)
                doc.save(twocol_pdf)

            full_text = read_order(twocol_pdf, 0)
            for token in ("Full Width Paper Title", "LEFT_ONE", "LEFT_THREE", "RIGHT_ONE", "RIGHT_THREE"):
                self.assertIn(token, full_text, full_text)
            self.assertLess(full_text.index("Full Width Paper Title"), full_text.index("LEFT_ONE"), full_text)
            self.assertLess(full_text.index("LEFT_ONE"), full_text.index("LEFT_TWO"), full_text)
            self.assertLess(full_text.index("LEFT_TWO"), full_text.index("LEFT_THREE"), full_text)
            self.assertLess(full_text.index("LEFT_THREE"), full_text.index("RIGHT_ONE"), full_text)
            self.assertLess(full_text.index("RIGHT_ONE"), full_text.index("RIGHT_TWO"), full_text)
            self.assertLess(full_text.index("RIGHT_TWO"), full_text.index("RIGHT_THREE"), full_text)

            sel_text = read_order(twocol_pdf, 0, 40.0, 135.0, 560.0, 215.0)
            self.assertNotIn("Full Width Paper Title", sel_text, sel_text)
            self.assertLess(sel_text.index("LEFT_THREE"), sel_text.index("RIGHT_ONE"), sel_text)

            # Encrypted copy-restricted PDF must return empty/denied.
            no_copy_pdf = Path(tmp) / "nocopy.pdf"
            with pymupdf.open(twocol_pdf) as doc:
                doc.save(
                    no_copy_pdf,
                    encryption=pymupdf.PDF_ENCRYPT_AES_256,
                    user_pw="",
                    owner_pw="owner-secret",
                    permissions=pymupdf.PDF_PERM_PRINT,
                )
            self.assertEqual(read_order(no_copy_pdf, 0), "")

            # Highlight annotation must include author (/T) and underlying quote text.
            annot_pdf = Path(tmp) / "annot_meta.pdf"
            with pymupdf.open() as doc:
                p = doc.new_page(width=500, height=600)
                p.insert_text((50, 100), "Important highlighted phrase here", fontsize=12)
                rects = p.search_for("highlighted phrase")
                self.assertTrue(rects)
                annot = p.add_highlight_annot(rects)
                annot.set_info(title="Alice Reviewer", content="Please verify this")
                annot.update()
                doc.save(annot_pdf)
            annots = page_annots(annot_pdf, 0)
            self.assertEqual(len(annots), 1, annots)
            self.assertEqual(annots[0]["type"], "highlight")
            self.assertEqual(annots[0]["author"], "Alice Reviewer")
            self.assertEqual(annots[0]["contents"], "Please verify this")
            self.assertIn("highlighted phrase", annots[0]["quote"])

    def test_mupdf_bridge_single_open_chunked_search_fast(self):
        if not BRIDGE_DLL.is_file():
            self.skipTest("leaflet_mupdf_path.dll not built")
        import ctypes
        import json
        import time

        bridge = ctypes.CDLL(str(BRIDGE_DLL))
        bridge.leaflet_pdf_search_open.argtypes = [ctypes.c_char_p]
        bridge.leaflet_pdf_search_open.restype = ctypes.c_void_p
        bridge.leaflet_pdf_search_chunk.argtypes = [
            ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int, ctypes.c_int, ctypes.c_int,
            ctypes.POINTER(ctypes.c_char_p),
        ]
        bridge.leaflet_pdf_search_chunk.restype = ctypes.c_int
        bridge.leaflet_pdf_search_close.argtypes = [ctypes.c_void_p]
        bridge.leaflet_pdf_search_close.restype = None
        bridge.leaflet_pdf_free.argtypes = [ctypes.c_void_p]
        bridge.leaflet_pdf_free.restype = None

        with tempfile.TemporaryDirectory() as tmp:
            big_pdf = Path(tmp) / "search_60p.pdf"
            target_pages = [0, 29, 59]
            with pymupdf.open() as doc:
                for pno in range(60):
                    p = doc.new_page(width=400, height=550)
                    p.insert_text((40, 80), f"Body text on page {pno + 1}")
                    if pno in target_pages:
                        p.insert_text((40, 140), "NEEDLE_TOKEN_XY")
                doc.save(big_pdf)

            t0 = time.perf_counter()
            handle = bridge.leaflet_pdf_search_open(str(big_pdf).encode("utf-8"))
            self.assertTrue(handle)
            hits = []
            try:
                for start in range(0, 60, 4):
                    out = ctypes.c_char_p()
                    ok = bridge.leaflet_pdf_search_chunk(
                        handle, b"NEEDLE_TOKEN_XY", start, start + 4, 1000, ctypes.byref(out)
                    )
                    self.assertEqual(ok, 1)
                    try:
                        chunk = json.loads(out.value.decode("utf-8")) if out.value else []
                    finally:
                        if out:
                            bridge.leaflet_pdf_free(out)
                    hits.extend(chunk)
            finally:
                bridge.leaflet_pdf_search_close(handle)
            elapsed = time.perf_counter() - t0

            self.assertEqual([h["p"] for h in hits], target_pages, hits)
            self.assertLess(elapsed, 3.0, f"Chunked search took too long: {elapsed:.2f}s")
