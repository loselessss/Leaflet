"""Tests for native MuPDF-backed EPUB 2/3 reflow reading and Qt 6 shell integration."""

import ctypes
import io
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
import zipfile

from PIL import Image
import pymupdf


ROOT = Path(__file__).resolve().parents[1]
NATIVE_BIN = ROOT / "native" / "bin"
BRIDGE_DLL = NATIVE_BIN / "leaflet_mupdf_path.dll"
QT_SHELL_EXE = NATIVE_BIN / "qt_shell" / "leaflet-qt.exe"


def _make_png_bytes(color=(30, 144, 255), size=(64, 64)):
    buf = io.BytesIO()
    Image.new("RGB", size, color).save(buf, format="PNG")
    return buf.getvalue()


def create_epub3(path, *, chapters=2, repeat=35):
    png = _make_png_bytes()
    manifest_items = ['<item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>',
                      '<item id="img1" href="fig.png" media-type="image/png"/>']
    spine_items = []
    toc_items = []
    files = {}
    for i in range(1, chapters + 1):
        name = f"ch{i}.xhtml"
        manifest_items.append(f'<item id="c{i}" href="{name}" media-type="application/xhtml+xml"/>')
        spine_items.append(f'<itemref idref="c{i}"/>')
        title = f"제{i}장 한글 챕터" if i == 1 else f"Chapter {i} Details"
        toc_items.append(f'<li><a href="{name}">{title}</a></li>')
        link_html = '<a href="ch2.xhtml">2장으로 이동</a>' if i == 1 and chapters >= 2 else ""
        img_html = '<p><img src="fig.png" alt="blue box"/></p>' if i == 1 else ""
        body_text = ("한글과 English 본문이 자연스럽게 줄바꿈되는지 확인합니다. " * repeat)
        files[f"OEBPS/{name}"] = (
            '<?xml version="1.0" encoding="utf-8"?>'
            '<html xmlns="http://www.w3.org/1999/xhtml"><body>'
            f"<h1>{title}</h1>"
            f"<p>Marker-{i} {link_html}</p>"
            f"{img_html}"
            f"<p>{body_text}</p>"
            "</body></html>"
        )
    with zipfile.ZipFile(path, "w") as z:
        z.writestr("mimetype", "application/epub+zip", compress_type=zipfile.ZIP_STORED)
        z.writestr(
            "META-INF/container.xml",
            '<?xml version="1.0"?>'
            '<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">'
            '<rootfiles><rootfile full-path="OEBPS/content.opf" '
            'media-type="application/oebps-package+xml"/></rootfiles></container>',
        )
        z.writestr(
            "OEBPS/content.opf",
            '<?xml version="1.0" encoding="utf-8"?>'
            '<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="uid">'
            '<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">'
            '<dc:identifier id="uid">urn:uuid:leaflet-epub3-test</dc:identifier>'
            "<dc:title>Leaflet EPUB 3 Test</dc:title><dc:language>ko</dc:language></metadata>"
            f'<manifest>{"".join(manifest_items)}</manifest>'
            f'<spine>{"".join(spine_items)}</spine></package>',
        )
        z.writestr(
            "OEBPS/nav.xhtml",
            '<?xml version="1.0" encoding="utf-8"?>'
            '<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops">'
            f'<body><nav epub:type="toc"><ol>{"".join(toc_items)}</ol></nav></body></html>',
        )
        z.writestr("OEBPS/fig.png", png)
        for arcname, content in files.items():
            z.writestr(arcname, content)


def create_epub2(path):
    with zipfile.ZipFile(path, "w") as z:
        z.writestr("mimetype", "application/epub+zip", compress_type=zipfile.ZIP_STORED)
        z.writestr(
            "META-INF/container.xml",
            '<?xml version="1.0"?>'
            '<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">'
            '<rootfiles><rootfile full-path="content.opf" '
            'media-type="application/oebps-package+xml"/></rootfiles></container>',
        )
        z.writestr(
            "content.opf",
            '<?xml version="1.0" encoding="utf-8"?>'
            '<package xmlns="http://www.idpf.org/2007/opf" version="2.0" unique-identifier="uid">'
            '<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">'
            '<dc:identifier id="uid">urn:uuid:leaflet-epub2-test</dc:identifier>'
            "<dc:title>EPUB 2 Sample</dc:title><dc:language>ko</dc:language></metadata>"
            "<manifest>"
            '<item id="ncx" href="toc.ncx" media-type="application/x-dtbncx+xml"/>'
            '<item id="c1" href="c1.xhtml" media-type="application/xhtml+xml"/>'
            '<item id="c2" href="c2.xhtml" media-type="application/xhtml+xml"/>'
            "</manifest>"
            '<spine toc="ncx"><itemref idref="c1"/><itemref idref="c2"/></spine></package>',
        )
        z.writestr(
            "toc.ncx",
            '<?xml version="1.0" encoding="utf-8"?>'
            '<ncx xmlns="http://www.daisy.org/z3986/2005/ncx/" version="2005-1">'
            "<head/><docTitle><text>EPUB 2 Sample</text></docTitle><navMap>"
            '<navPoint id="p1" playOrder="1"><navLabel><text>1장</text></navLabel><content src="c1.xhtml"/></navPoint>'
            '<navPoint id="p2" playOrder="2"><navLabel><text>2장</text></navLabel><content src="c2.xhtml"/></navPoint>'
            "</navMap></ncx>",
        )
        z.writestr(
            "c1.xhtml",
            '<?xml version="1.0" encoding="utf-8"?>'
            '<html xmlns="http://www.w3.org/1999/xhtml"><body><h1>EPUB2 한글</h1>'
            "<p>첫 번째 장 내용입니다.</p></body></html>",
        )
        z.writestr(
            "c2.xhtml",
            '<?xml version="1.0" encoding="utf-8"?>'
            '<html xmlns="http://www.w3.org/1999/xhtml"><body><h1>Chapter Two</h1>'
            "<p>Second chapter body text.</p></body></html>",
        )


def _load_bridge():
    mupdf_dir = Path(pymupdf.__file__).parent
    os.add_dll_directory(str(mupdf_dir))
    # Use PyDLL so the GIL remains held: pymupdf shares mupdfcpp64.dll and
    # installs Python-level warning callbacks in this test process.
    lib = ctypes.PyDLL(str(BRIDGE_DLL))
    lib.leaflet_pdf_free.argtypes = [ctypes.c_void_p]
    lib.leaflet_pdf_set_layout.argtypes = [
        ctypes.c_char_p, ctypes.c_float, ctypes.c_float, ctypes.c_float, ctypes.c_char_p
    ]
    lib.leaflet_pdf_set_layout.restype = ctypes.c_int
    lib.leaflet_pdf_evict_doc.argtypes = [ctypes.c_char_p]
    lib.leaflet_pdf_is_reflowable.argtypes = [ctypes.c_char_p]
    lib.leaflet_pdf_is_reflowable.restype = ctypes.c_int
    lib.leaflet_pdf_inspect.argtypes = [
        ctypes.c_char_p, ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_double),
        ctypes.c_int, ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int),
    ]
    lib.leaflet_pdf_inspect.restype = ctypes.c_int
    lib.leaflet_pdf_relayout.argtypes = [
        ctypes.c_char_p, ctypes.c_int, ctypes.c_float, ctypes.c_float, ctypes.c_float,
        ctypes.c_char_p, ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int),
        ctypes.POINTER(ctypes.c_double), ctypes.c_int,
    ]
    lib.leaflet_pdf_relayout.restype = ctypes.c_int
    lib.leaflet_pdf_render_bgra.argtypes = [
        ctypes.c_char_p, ctypes.c_int, ctypes.c_float, ctypes.c_int,
        ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int),
        ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_void_p),
    ]
    lib.leaflet_pdf_render_bgra.restype = ctypes.c_int
    lib.leaflet_pdf_outline.argtypes = [ctypes.c_char_p, ctypes.POINTER(ctypes.c_void_p)]
    lib.leaflet_pdf_outline.restype = ctypes.c_int
    lib.leaflet_pdf_page_links.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.POINTER(ctypes.c_void_p)]
    lib.leaflet_pdf_page_links.restype = ctypes.c_int
    lib.leaflet_pdf_search_open.argtypes = [ctypes.c_char_p]
    lib.leaflet_pdf_search_open.restype = ctypes.c_void_p
    lib.leaflet_pdf_search_chunk.argtypes = [
        ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int, ctypes.c_int, ctypes.c_int,
        ctypes.POINTER(ctypes.c_void_p),
    ]
    lib.leaflet_pdf_search_chunk.restype = ctypes.c_int
    lib.leaflet_pdf_search_close.argtypes = [ctypes.c_void_p]
    lib.leaflet_pdf_select_text.argtypes = [
        ctypes.c_char_p, ctypes.c_int,
        ctypes.c_float, ctypes.c_float, ctypes.c_float, ctypes.c_float,
        ctypes.POINTER(ctypes.c_float), ctypes.c_int,
        ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_void_p),
    ]
    lib.leaflet_pdf_select_text.restype = ctypes.c_int
    lib.leaflet_pdf_convert_to_pdf.argtypes = [ctypes.c_char_p, ctypes.c_char_p]
    lib.leaflet_pdf_convert_to_pdf.restype = ctypes.c_int
    return lib


@unittest.skipUnless(
    BRIDGE_DLL.is_file() or os.environ.get("LEAFLET_STRICT_NATIVE_TESTS") == "1",
    "leaflet_mupdf_path.dll not built",
)
class EpubReflowBridgeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not BRIDGE_DLL.is_file():
            raise AssertionError("leaflet_mupdf_path.dll not built (required under --strict-native)")
        cls.lib = _load_bridge()

    def _read_json(self, ptr):
        try:
            return json.loads(ctypes.cast(ptr, ctypes.c_char_p).value.decode("utf-8"))
        finally:
            self.lib.leaflet_pdf_free(ptr)

    def _render_mean_luma(self, path_b, page=0):
        w, h, stride = ctypes.c_int(), ctypes.c_int(), ctypes.c_int()
        pix = ctypes.c_void_p()
        ok = self.lib.leaflet_pdf_render_bgra(
            path_b, page, 0.5, 512, ctypes.byref(w), ctypes.byref(h),
            ctypes.byref(stride), ctypes.byref(pix),
        )
        self.assertEqual(ok, 1)
        try:
            buf = ctypes.string_at(pix, stride.value * h.value)
            img = Image.frombytes("RGBA", (w.value, h.value), buf, "raw", "BGRA").convert("RGB")
            raw = img.tobytes()
            n_px = len(raw) // 3
            return sum(
                0.299 * raw[i] + 0.587 * raw[i + 1] + 0.114 * raw[i + 2]
                for i in range(0, len(raw), 3)
            ) / n_px, img
        finally:
            self.lib.leaflet_pdf_free(pix)

    def test_epub3_reflow_links_search_themes_and_pdf_export(self):
        with tempfile.TemporaryDirectory() as td:
            epub = Path(td) / "sample.epub"
            out_pdf = Path(td) / "exported.pdf"
            create_epub3(epub, chapters=2, repeat=80)
            path_b = str(epub).encode("utf-8")
            try:
                self.assertEqual(self.lib.leaflet_pdf_is_reflowable(path_b), 1)
                light_css = b"@page { margin: 36pt; background-color: #ffffff; } html, body { margin: 0; background-color: #ffffff; color: #1b1b1b; }"
                self.assertEqual(self.lib.leaflet_pdf_set_layout(path_b, 480.0, 680.0, 12.0, light_css), 1)

                count = ctypes.c_int()
                sizes = (ctypes.c_double * 1024)()
                cmyk = ctypes.c_int()
                needs_pw = ctypes.c_int()
                self.assertEqual(self.lib.leaflet_pdf_inspect(
                    path_b, ctypes.byref(count), sizes, 512, ctypes.byref(cmyk), ctypes.byref(needs_pw)), 1)
                self.assertGreaterEqual(count.value, 3)

                # TOC & internal link
                raw = ctypes.c_void_p()
                self.assertEqual(self.lib.leaflet_pdf_outline(path_b, ctypes.byref(raw)), 1)
                toc = self._read_json(raw)
                self.assertGreaterEqual(len(toc), 2)
                self.assertIn("한글", toc[0]["title"])

                raw_links = ctypes.c_void_p()
                self.assertEqual(self.lib.leaflet_pdf_page_links(path_b, 0, ctypes.byref(raw_links)), 1)
                links = self._read_json(raw_links)
                self.assertTrue(any(not lk["external"] and lk["page"] >= 1 for lk in links), links)

                # Search Korean text across pages
                sh = self.lib.leaflet_pdf_search_open(path_b)
                self.assertTrue(sh)
                try:
                    raw_hits = ctypes.c_void_p()
                    self.assertEqual(self.lib.leaflet_pdf_search_chunk(
                        sh, "한글".encode("utf-8"), 0, count.value, 50, ctypes.byref(raw_hits)), 1)
                    hits = self._read_json(raw_hits)
                    self.assertGreater(len(hits), 0)
                finally:
                    self.lib.leaflet_pdf_search_close(sh)

                # Light vs sepia vs dark theme pixel sanity
                light_luma, light_img = self._render_mean_luma(path_b, 0)
                # Embedded blue PNG should appear on page 0
                light_raw = light_img.tobytes()
                has_blue = any(
                    light_raw[i + 2] > 200 and light_raw[i] < 80
                    for i in range(0, len(light_raw), 3)
                )
                self.assertTrue(has_blue, "Embedded PNG image missing on EPUB page 0")

                sepia_css = b"@page { margin: 36pt; background-color: #f6eedc; } html, body { margin: 0; background-color: #f6eedc; color: #2f2618; }"
                dark_css = b"@page { margin: 36pt; background-color: #1e1e1e; } html, body { margin: 0; background-color: #1e1e1e; color: #e2e4e8; }"

                # Relayout with larger font increases page count and preserves bookmark near mid-doc
                new_pg = ctypes.c_int()
                new_count = ctypes.c_int()
                self.assertEqual(self.lib.leaflet_pdf_relayout(
                    path_b, 1, 480.0, 680.0, 20.0, sepia_css,
                    ctypes.byref(new_pg), ctypes.byref(new_count), sizes, 512), 1)
                self.assertGreater(new_count.value, count.value)
                self.assertGreaterEqual(new_pg.value, 1)
                sepia_luma, _ = self._render_mean_luma(path_b, 0)

                self.assertEqual(self.lib.leaflet_pdf_relayout(
                    path_b, new_pg.value, 480.0, 680.0, 20.0, dark_css,
                    ctypes.byref(new_pg), ctypes.byref(new_count), sizes, 512), 1)
                dark_luma, _ = self._render_mean_luma(path_b, 0)

                self.assertGreater(light_luma, sepia_luma)
                self.assertGreater(sepia_luma, dark_luma + 80.0)

                # PDF export produces valid PDF with selectable text
                self.assertEqual(self.lib.leaflet_pdf_convert_to_pdf(path_b, str(out_pdf).encode("utf-8")), 1)
                self.assertTrue(out_pdf.is_file())
                with pymupdf.open(out_pdf) as pdf:
                    self.assertEqual(len(pdf), new_count.value)
                    self.assertIn("Marker-1", pdf[0].get_text())
            finally:
                self.lib.leaflet_pdf_evict_doc(path_b)

    def test_epub2_ncx_and_large_epub_eviction(self):
        with tempfile.TemporaryDirectory() as td:
            epub2 = Path(td) / "legacy.epub"
            create_epub2(epub2)
            p2 = str(epub2).encode("utf-8")
            try:
                count = ctypes.c_int()
                sizes = (ctypes.c_double * 1024)()
                self.assertEqual(self.lib.leaflet_pdf_inspect(p2, ctypes.byref(count), sizes, 512, None, None), 1)
                self.assertGreaterEqual(count.value, 2)
                raw = ctypes.c_void_p()
                self.assertEqual(self.lib.leaflet_pdf_outline(p2, ctypes.byref(raw)), 1)
                toc = self._read_json(raw)
                self.assertEqual(len(toc), 2)
            finally:
                self.lib.leaflet_pdf_evict_doc(p2)

            big = Path(td) / "large.epub"
            create_epub3(big, chapters=60, repeat=40)
            pb = str(big).encode("utf-8")
            try:
                count = ctypes.c_int()
                sizes = (ctypes.c_double * 1024)()
                self.assertEqual(self.lib.leaflet_pdf_inspect(pb, ctypes.byref(count), sizes, 512, None, None), 1)
                self.assertGreaterEqual(count.value, 60)
                import re as _re

                def page_text(pg_idx):
                    rects = (ctypes.c_float * (512 * 4))()
                    rect_count = ctypes.c_int()
                    raw_txt = ctypes.c_void_p()
                    self.assertEqual(self.lib.leaflet_pdf_select_text(
                        pb, pg_idx, 0.0, 0.0, 2000.0, 2400.0,
                        rects, 512, ctypes.byref(rect_count), ctypes.byref(raw_txt)), 1)
                    try:
                        return ctypes.cast(raw_txt, ctypes.c_char_p).value.decode("utf-8", errors="replace") if raw_txt.value else ""
                    finally:
                        if raw_txt.value:
                            self.lib.leaflet_pdf_free(raw_txt)

                before_txt = page_text(20)
                m = _re.search(r"Chapter \d+ Details|제\d+장 한글 챕터|Marker-\d+", before_txt)
                self.assertIsNotNone(m, f"Expected chapter anchor on page 20, got: {before_txt[:120]!r}")
                anchor_marker = m.group(0)

                new_pg = ctypes.c_int()
                new_count = ctypes.c_int()
                self.assertEqual(self.lib.leaflet_pdf_relayout(
                    pb, 20, 420.0, 620.0, 20.0, b"@page { margin: 36pt; }",
                    ctypes.byref(new_pg), ctypes.byref(new_count), sizes, 512), 1)
                self.assertGreater(new_count.value, count.value)
                self.assertGreaterEqual(new_pg.value, 10)
                after_css_txt = " ".join(page_text(new_pg.value).split())
                self.assertIn(anchor_marker, after_css_txt,
                              f"Expected {anchor_marker!r} on page {new_pg.value} after CSS change, got {after_css_txt[:120]!r}")

                # Second relayout with identical CSS exercises the strict fz_bookmark layout-only path
                same_css_pg = ctypes.c_int()
                same_css_count = ctypes.c_int()
                self.assertEqual(self.lib.leaflet_pdf_relayout(
                    pb, new_pg.value, 420.0, 620.0, 14.0, b"@page { margin: 36pt; }",
                    ctypes.byref(same_css_pg), ctypes.byref(same_css_count), sizes, 512), 1)
                self.assertGreater(same_css_count.value, 0)
                self.assertGreaterEqual(same_css_pg.value, 10)
                after_same_txt = " ".join(page_text(same_css_pg.value).split())
                self.assertIn(anchor_marker, after_same_txt,
                              f"Expected {anchor_marker!r} on page {same_css_pg.value} after same-CSS relayout, got {after_same_txt[:120]!r}")
            finally:
                self.lib.leaflet_pdf_evict_doc(pb)


@unittest.skipUnless(
    QT_SHELL_EXE.is_file() or os.environ.get("LEAFLET_STRICT_NATIVE_TESTS") == "1",
    "leaflet-qt.exe not built",
)
class EpubQtShellSmokeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not QT_SHELL_EXE.is_file():
            raise AssertionError("leaflet-qt.exe not built (required under --strict-native)")
    def test_native_qt_shell_smoke_opens_epub(self):
        with tempfile.TemporaryDirectory() as td:
            epub = Path(td) / "smoke.epub"
            create_epub3(epub, chapters=2, repeat=25)
            env = dict(
                os.environ,
                LEAFLET_NATIVE_BIN=str(NATIVE_BIN),
                LEAFLET_MUPDF_DIR=str(Path(pymupdf.__file__).parent),
            )
            env.pop("QT_QPA_PLATFORM", None)
            proc = subprocess.run(
                [str(QT_SHELL_EXE), "--smoke", str(epub)],
                env=env,
                capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=30,
            )
            self.assertEqual(proc.returncode, 0, f"stderr={proc.stderr}\nstdout={proc.stdout}")
            payload = json.loads(proc.stdout.strip().splitlines()[-1])
            self.assertTrue(payload.get("ok"), payload)
            self.assertGreaterEqual(int(payload.get("pages", 0)), 2, payload)

    def test_epub_ui_guards_and_settings_wiring(self):
        main_cpp = (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")
        self.assertIn('.endsWith(QStringLiteral(".epub")', main_cpp)
        self.assertIn("*.epub", main_cpp)
        self.assertIn("tab->exportEpubToPdf()", main_cpp)
        settings_cpp = (ROOT / "native" / "qt_shell" / "src" / "settings_store.cpp").read_text(encoding="utf-8")
        for key in ("epub_font_size", "epub_margin_pt", "epub_theme", "epub_auto_reflow", "epub_bookmarks"):
            self.assertIn(key, settings_cpp)


if __name__ == "__main__":
    unittest.main()
