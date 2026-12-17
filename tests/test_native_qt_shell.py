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
        for launcher in ("run.py", "run.pyw", "run_profile.pyw"):
            for extra_args in ([], ["--native-qt"]):
                with self.subTest(launcher=launcher, extra_args=extra_args):
                    res = subprocess.run(
                        [sys.executable, str(ROOT / launcher), *extra_args, "--smoke", str(self.pdf_path)],
                        env=env,
                        capture_output=True,
                        text=True,
                        timeout=20,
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
