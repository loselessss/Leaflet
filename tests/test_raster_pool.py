"""Real child-process checks for the shared CPU raster scheduler."""
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

import pymupdf
from pdfeditor.raster_pool import RasterPool


class PoolTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.paths = []
        for n in (1, 2):
            path = Path(directory.name) / f"{n}.pdf"
            with pymupdf.open() as doc:
                page = doc.new_page(width=100, height=100)
                page.draw_rect((5, 5, 40, 40), fill=(1, 0, 0) if n == 1 else (0, 1, 0))
                doc.save(path)
            self.paths.append(path)
        self.pool = RasterPool()
        self.addCleanup(self.pool.shutdown)

    def test_reuse_after_release_and_failure(self):
        from pdfeditor import dev_trace
        dev_trace.set_capture(True)
        self.addCleanup(dev_trace.set_capture, False)
        dev_trace.drain()
        for i, path in enumerate(self.paths):
            owner = object()
            job = dict(path=str(path), max_page_bytes=160000)
            req = dict(page=0, zoom=.5, display_list=False)
            _, pixels = self.pool.render(owner, "thumbnail", job, req)
            with pymupdf.open(path) as doc:
                self.assertEqual(pixels, doc[0].get_pixmap(matrix=pymupdf.Matrix(.5, .5)).samples)
            if i == 0:
                child = self.pool.slots[0].process
            self.assertIs(self.pool.slots[0].process, child)
            self.pool.release(owner)
            path.unlink()
        self.assertTrue(any("사이드바 썸네일" in e[1] for e in dev_trace.drain()))
        with self.assertRaises(ValueError):
            self.pool.render(object(), "reader", job, req)
        self.assertIsNotNone(child.poll())

    def test_ocr_input_uses_parent_pool(self):
        try:
            from pdfeditor.ocr import OcrWorker
            from PyQt5.QtCore import QCoreApplication
        except ModuleNotFoundError as exc:
            if exc.name and exc.name.startswith("PyQt5"):
                self.skipTest("PyQt5 not installed")
            raise
        app = QCoreApplication.instance() or QCoreApplication([])
        script = """from pdfeditor import ocr_subprocess as o
o._build_engine = lambda engine: None
o._preprocess = lambda image: image
o._recognize = lambda engine, img, zoom, tiled: [[img.shape[0], img.shape[1]]]
raise SystemExit(o.main())"""
        worker = OcrWorker(str(self.paths[0]), None, [0], "rapidocr")
        errors, pages = [], []
        worker.failed.connect(errors.append)
        worker.page_done.connect(lambda page, items: pages.append(items))
        with patch("pdfeditor.paths.ocr_command", return_value=[sys.executable, "-c", script]), \
             patch("pdfeditor.raster_pool.pool", self.pool):
            worker.run()
        self.assertFalse(errors, errors)
        self.assertEqual(pages, [[[600, 600]]])
        self.assertIsNone(self.pool.slots[0].process.poll())
        self.assertIsNone(self.pool.slots[0].owner)

    def test_four_pages_reuse_children_across_documents(self):
        from threading import Barrier
        from pdfeditor.sidebar_thumbnail_worker import _executor
        barrier = Barrier(4, timeout=10)

        def render(page):
            with self.pool.lease(owner, "thumbnail", None) as slot:
                barrier.wait()
                slot.render(owner, job, dict(page=page, zoom=.5, display_list=False), None)
                return slot.process.pid

        with patch("pdfeditor.raster_pool.worker_limit", return_value=4):
            batches = []
            for path in self.paths:
                with pymupdf.open(path) as doc:
                    for _ in range(3):
                        doc.new_page(width=100, height=100)
                    doc.saveIncr()
                owner = object()
                job = dict(path=str(path), max_page_bytes=160000)
                batches.append(set(_executor.map(render, range(4))))
                self.pool.release(owner)
            self.assertEqual(len(batches[0]), 4)
            self.assertEqual(*batches)

    def test_thumbnail_disk_hit_across_views(self):
        from pdfeditor.sidebar_thumbnail_worker import cached_thumbnail
        identity = (str(self.paths[0]), (1, 2))
        pixels = (2, 2, 6, bytes(range(12)))
        with patch("pdfeditor.paths.user_data_dir", return_value=str(self.paths[0].parent)), \
             patch("pdfeditor.settings.disk_cache_mb", return_value=32):
            cached_thumbnail(identity, 0, .5, lambda: pixels, "thumbnail")
            result = cached_thumbnail(identity, 0, .5, lambda: self.fail("cache miss"), "organizer")
            self.assertEqual(result, pixels)


class NativeRasterPoolRuntimeTests(unittest.TestCase):
    def test_native_cpp_raster_pool_runtime_suite(self):
        import os
        if os.name != "nt":
            self.skipTest("Windows native runtime test")
        from tests.test_native_runtime_regressions import _make_pdf, run_native_self_test
        with tempfile.TemporaryDirectory() as td:
            pdf = _make_pdf(Path(td) / "pool.pdf", "NativePool", pages=6)
            data = run_native_self_test("raster_pool", [str(pdf)])
            self.assertTrue(data["ok"], data)
