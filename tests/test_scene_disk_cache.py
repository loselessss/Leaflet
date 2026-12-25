from contextlib import closing
import os
from pathlib import Path
import sqlite3
import tempfile
import unittest
from unittest.mock import patch

import pymupdf
from pdfeditor.core import Document
from pdfeditor import scene_disk_cache as cache
from pdfeditor.gpu_raster import VectorPage, VectorImage


class SceneDiskCacheTests(unittest.TestCase):
    def test_decoder_color_cache_is_separate(self):
        args = ("sample", 0, 1.0, False)
        with patch.dict(os.environ, LEAFLET_DX12_COLOR_IMPORT="0"):
            legacy = cache._digest_key(*args)
        with patch.dict(os.environ, LEAFLET_DX12_COLOR_IMPORT="1"):
            self.assertNotEqual(cache._digest_key(*args), legacy)

    def test_legacy_database_gains_version_and_eviction_index(self):
        from pdfeditor import settings

        self.assertEqual(settings.disk_cache_mb(), 1024)
        database = self.root / "cache" / "gpu-scenes.sqlite3"
        database.parent.mkdir()
        with closing(sqlite3.connect(database)) as legacy, legacy:
            legacy.execute("CREATE TABLE scenes (key TEXT PRIMARY KEY, data BLOB, used REAL)")
            legacy.execute("INSERT INTO scenes VALUES ('existing', X'0102', 0)")
        db = cache._connect()
        try:
            self.assertEqual(db.execute("PRAGMA user_version").fetchone(), (cache.CACHE_SCHEMA_VERSION,))
            self.assertIn('scenes_used', {row[1] for row in db.execute("PRAGMA index_list(scenes)")})
            self.assertEqual(db.execute("SELECT data FROM scenes WHERE key='existing'").fetchone(), (b'\x01\x02',))
        finally:
            db.close()

    def test_repeated_image_hashes_once_but_validates_each_reference(self):
        import hashlib
        import copy
        pixels = bytes((20, 30, 40, 255)) * 1024
        images = [VectorImage(pixels, 32, 32, 128, (32, 0, 0, 32, i, 0),
                              source_index=i) for i in range(5)]
        with patch.object(cache.hashlib, "sha256", wraps=hashlib.sha256) as digest:
            encoded = cache._encode(images)
            self.assertEqual(digest.call_count, 1)
        sources = {i: pixels for i in range(5)}
        with patch.object(cache.hashlib, "sha256", wraps=hashlib.sha256) as digest:
            decoded = cache._decode(encoded, cache._types(), sources)
            self.assertEqual(digest.call_count, 1)
        self.assertEqual(decoded, tuple(images))
        corrupted = copy.deepcopy(encoded)
        corrupted[-1]["fields"]["pixels"]["sha256"] = "0" * 64
        with self.assertRaisesRegex(ValueError, "source image changed"):
            cache._decode(corrupted, cache._types(), sources)

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.redirect = patch("pdfeditor.paths.user_data_dir", return_value=str(self.root))
        self.redirect.start()
        self.settings = patch("pdfeditor.settings.PATH", str(self.root / "settings.json"))
        self.settings.start()
        self.path = self.root / "sample.pdf"
        with pymupdf.open() as pdf:
            page = pdf.new_page()
            page.insert_text((20, 30), "Cache example")
            pdf.save(self.path)

    def tearDown(self):
        self.redirect.stop()
        self.settings.stop()
        self.temp.cleanup()

    def ready_hash(self, doc):
        cache.key(doc, 0, 1, False)
        job = doc._disk_cache_hash_job
        job.future.result(timeout=5)
        self.assertIsNotNone(cache.key(doc, 0, 1, False))

    def test_reopen_uses_scene_without_extraction(self):
        doc = Document(str(self.path))
        self.ready_hash(doc)
        scene = doc.gpu_vector_page(0)
        doc.close()
        doc = Document(str(self.path))
        self.ready_hash(doc)
        try:
            with patch("pdfeditor.meta.APP_VERSION", "app-only-update"), \
                    patch("pdfeditor.gpu_raster.vector_page_from_pymupdf", side_effect=AssertionError):
                self.assertEqual(doc.gpu_vector_page(0), scene)
        finally:
            doc.close()

    def test_unmodified_pdf_reader_can_reuse_scratch_cache_until_annotations_change(self):
        def open_reader():
            return Document(str(self.path), read_only=True, annotations_enabled=True,
                            annotations_in_pdf=True)

        doc = open_reader()
        try:
            self.ready_hash(doc)
            key = cache.key(doc, 0, 1, False)
            self.assertIsNotNone(key)
        finally:
            doc.close()

        doc = open_reader()
        try:
            self.ready_hash(doc)
            self.assertEqual(cache.key(doc, 0, 1, False), key)
            doc.add_note(0, 50, 50, "Unsaved note")
            self.assertIsNone(cache.key(doc, 0, 1, False))
            doc.save_reader_pdf(self.path)
        finally:
            doc.close()

        doc = open_reader()
        try:
            self.ready_hash(doc)
            saved_key = cache.key(doc, 0, 1, False)
            self.assertIsNotNone(saved_key)
            self.assertNotEqual(saved_key, key)
        finally:
            doc.close()

    def test_memory_only_lookup_does_not_restore_disk_scene(self):
        doc = Document(str(self.path))
        self.ready_hash(doc)
        try:
            with patch.object(doc, "_load_disk_gpu_scene") as restore:
                self.assertIsNone(doc.cached_gpu_vector_page(0, memory_only=True))
                restore.assert_not_called()
        finally:
            doc.close()

    def test_source_document_bypasses_existing_scene_without_changing_the_cache(self):
        installed = Document(str(self.path))
        development = Document(str(self.path), disk_render_cache=False)
        try:
            self.ready_hash(installed)
            key = installed.gpu_scene_disk_cache_key(0)
            scene = installed.gpu_vector_page(0)
            self.assertEqual(cache.load(key), scene)
            with patch('pdfeditor.file_digest.FileDigest', side_effect=AssertionError('source hashing')):
                self.assertIsNone(development.gpu_scene_disk_cache_key(0))
                self.assertIsNone(development._load_disk_gpu_scene(0, 1.0))
                development._save_disk_gpu_scene(0, scene)
            self.assertEqual(cache.load(key), scene)
        finally:
            development.close()
            installed.close()

    def test_sidebar_cache_survives_reopen_and_checks_revision(self):
        from pdfeditor.sidebar_thumbnail_worker import cached_thumbnail
        from unittest.mock import Mock

        render = Mock(return_value=(1, 1, 3, bytes([10, 15, 20])))
        identity = (str(self.path), (1, 2, 3, 4))
        first = cached_thumbnail(identity, 0, .2, render, "thumbnail")
        self.assertEqual(cached_thumbnail(identity, 0, .2, render, "organizer"), first)
        render.assert_called_once()
        cached_thumbnail((str(self.path), (1, 2, 3, 5)), 0, .2, render, "thumbnail")
        self.assertEqual(render.call_count, 2)

    def test_reader_preview_reopens_from_disk_and_respects_cache_off(self):
        from pdfeditor.sidebar_thumbnail_worker import _render

        pixels = (1, 1, 3, b"\x01\x02\x03")
        identity = str(self.path), (1, 2, 3, 4)
        with patch("pdfeditor.settings.disk_cache_mb", return_value=64):
            with patch("pdfeditor.sidebar_thumbnail_worker._rasterize", return_value=pixels):
                self.assertEqual(_render(tempfile.TemporaryDirectory(), self.path, 0, 1, identity),
                                 pixels)
            with patch("pdfeditor.sidebar_thumbnail_worker._rasterize", side_effect=AssertionError):
                self.assertEqual(_render(tempfile.TemporaryDirectory(), self.path, 0, 1, identity),
                                 pixels)
        with patch("pdfeditor.settings.disk_cache_mb", return_value=0):
            cache.trim()
        with patch("pdfeditor.settings.disk_cache_mb", return_value=64):
            with patch("pdfeditor.sidebar_thumbnail_worker._rasterize", return_value=pixels) as render:
                _render(tempfile.TemporaryDirectory(), self.path, 0, 1, identity)
                render.assert_called_once()

    def test_worker_loads_disk_scene_without_extraction(self):
        from pdfeditor.gpu_scene_worker import main
        import pickle
        doc = Document(str(self.path))
        self.ready_hash(doc)
        try:
            scene = doc.gpu_vector_page(0)
            key = doc.gpu_scene_disk_cache_key(0)
        finally:
            doc.close()
        result = self.root / "result.pickle"
        with patch("pdfeditor.gpu_scene_worker.compile_vector_page",
                   side_effect=AssertionError("Unexpected extraction")):
            self.assertEqual(main([str(self.path), str(result),
                                   "--disk-cache-key", key]), 0)
        with result.open("rb") as stream:
            self.assertEqual(pickle.load(stream), scene)

    def test_file_and_version_changes_invalidate(self):
        doc = Document(str(self.path))
        self.ready_hash(doc)
        try:
            first = cache.key(doc, 0, 1, False)
            with patch("pdfeditor.meta.APP_VERSION", "different"):
                self.assertEqual(first, cache.key(doc, 0, 1, False))
            with patch.object(cache, "SCENE_FORMAT_VERSION", 999):
                self.assertNotEqual(first, cache.key(doc, 0, 1, False))
            abi_target = "pdfeditor.d2d_backend.ABI_VERSION"
            try:
                from pdfeditor import _path_packer
                if hasattr(_path_packer, "GPU_ABI_VERSION"):
                    abi_target = "pdfeditor._path_packer.GPU_ABI_VERSION"
            except ImportError:
                pass
            with patch(abi_target, 999):
                self.assertNotEqual(first, cache.key(doc, 0, 1, False))
            with patch("pymupdf.VersionBind", "different"):
                self.assertNotEqual(first, cache.key(doc, 0, 1, False))
            doc.invalidate_render()
            self.assertIsNone(cache.key(doc, 0, 1, False))
        finally:
            doc.close()
        with self.path.open("ab") as stream:
            stream.write(b"\n% changed\n")
        doc = Document(str(self.path))
        self.ready_hash(doc)
        try:
            self.assertNotEqual(first, cache.key(doc, 0, 1, False))
        finally:
            doc.close()

    def test_corrupt_cache_is_a_miss(self):
        cache.save("broken", VectorPage(True))
        with sqlite3.connect(self.root / "cache" / "gpu-scenes.sqlite3") as db:
            db.execute("UPDATE scenes SET data=?", (b"invalid",))
        db.close()
        self.assertIsNone(cache.load("broken"))

    def test_protected_document_is_not_persisted(self):
        protected = self.root / "protected.pdf"
        with pymupdf.open(self.path) as pdf:
            pdf.save(protected, encryption=pymupdf.PDF_ENCRYPT_AES_256,
                     owner_pw="owner", user_pw="reader")
        doc = Document(str(protected), password="reader")
        try:
            self.assertIsNone(cache.key(doc, 0, 1, False))
        finally:
            doc.close()

    def test_worker_scene_is_reused_after_reopen(self):
        doc = Document(str(self.path))
        self.ready_hash(doc)
        scene = VectorPage(True, raster_scale=2, features=("image-downsample",))
        doc.install_gpu_vector_page(0, scene)
        doc.close()
        doc = Document(str(self.path))
        self.ready_hash(doc)
        try:
            self.assertEqual(doc.cached_gpu_vector_page(0, 2), scene)
            self.assertIsNone(doc.cached_gpu_vector_page(0, 4))
        finally:
            doc.close()

    def test_budget_evicts_oldest_and_roundtrips_pixels(self):
        def scene():
            return VectorPage(True, items=(VectorImage(
                os.urandom(40960), 64, 160, 256, (1, 0, 0, 1, 0, 0)),))
        first, second = scene(), scene()
        with patch.object(cache, "_limit", return_value=90000):
            cache.save("first", first)
            self.assertEqual(cache.load("first"), first)
            cache.save("second", second)
        self.assertIsNone(cache.load("first"))
        self.assertEqual(cache.load("second"), second)

    def test_image_reference_cache_restores_exact_pixels_and_transforms(self):
        from pdfeditor.gpu_raster import vector_page_from_pymupdf
        with pymupdf.open() as pdf:
            page = pdf.new_page()
            pixmap = pymupdf.Pixmap(pymupdf.csRGB, 256, 256, os.urandom(256*256*3), False)
            xref = page.insert_image(pymupdf.Rect(0, 0, 256, 256), pixmap=pixmap)
            page.insert_image(pymupdf.Rect(270, 0, 398, 128), xref=xref, rotate=90)
            scene = vector_page_from_pymupdf(page)
            cache.save("images", scene)
            self.assertIsNone(cache.load("images"))
            restored = cache.load("images", page)
            self.assertEqual(restored, scene)
            db = cache._connect()
            size = db.execute("SELECT length(data) FROM scenes WHERE key='images'").fetchone()[0]
            db.close()
            self.assertLess(size, 5000)

    def test_disabled_cache_clears_entries_and_skips_writes(self):
        from pdfeditor import settings
        cache.save("old", VectorPage(True))
        settings.set_disk_cache_mb(0)
        cache.trim()
        cache.save("new", VectorPage(True))
        settings.set_disk_cache_mb(100)
        self.assertIsNone(cache.load("old"))
        self.assertIsNone(cache.load("new"))

    def test_size_setting_validation(self):
        from pdfeditor import settings
        settings.set_disk_cache_mb(250)
        self.assertEqual(cache._limit(), 250*1024*1024)
        with self.assertRaises(ValueError):
            settings.set_disk_cache_mb(-1)

    def test_compiled_scene_uses_binary_without_json_or_source_replay(self):
        from pdfeditor.rust_scene_compiler import compile_vector_page
        from pdfeditor.scene_cache_packet import MAGIC
        with pymupdf.open(self.path) as doc:
            scene = compile_vector_page(doc[0], 2.)
        self.assertTrue(scene.supported, scene.reason)
        with patch.object(cache, '_encode', side_effect=AssertionError), \
                patch.object(cache, '_decode', side_effect=AssertionError), \
                patch.object(cache, '_source_pixels', side_effect=AssertionError):
            cache.save('compiled', scene)
            self.assertEqual(cache.load('compiled'), scene)
        with sqlite3.connect(self.root / 'cache' / 'gpu-scenes.sqlite3') as db:
            data, = db.execute("SELECT data FROM scenes WHERE key='compiled'").fetchone()
        db.close()
        self.assertTrue(data.startswith(MAGIC))

    def test_corrupt_binary_cache_is_a_miss_and_keeps_other_entries(self):
        from pdfeditor.rust_scene_compiler import compile_vector_page
        with pymupdf.open(self.path) as doc:
            scene = compile_vector_page(doc[0])
        cache.save('good', scene)
        cache.save('broken', scene)
        with sqlite3.connect(self.root / 'cache' / 'gpu-scenes.sqlite3') as db:
            data, = db.execute("SELECT data FROM scenes WHERE key='broken'").fetchone()
            db.execute("UPDATE scenes SET data=? WHERE key='broken'", (data[:-1],))
        db.close()
        self.assertIsNone(cache.load('broken'))
        self.assertEqual(cache.load('good'), scene)
