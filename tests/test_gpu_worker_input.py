"""Worker input must retain current pixels and outlive its source window."""
import os
from pathlib import Path
import pickle
import tempfile
import unittest
from unittest.mock import patch

import pymupdf as fitz

from pdfeditor.core import Document
from pdfeditor.gpu_scene_worker import main


class GpuWorkerInputTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name)
        self.source = self.root / "source.pdf"
        with fitz.open() as pdf:
            pdf.new_page(width=400, height=500)
            page = pdf.new_page(width=600, height=800)
            page.draw_rect((100, 100, 300, 400), fill=(1, 0, 0))
            page.set_cropbox(fitz.Rect(20, 30, 580, 760))
            page.set_rotation(90)
            pdf.save(self.source)

    def tearDown(self):
        self.directory.cleanup()

    def assert_pixels(self, document, index, target, worker_page):
        expected = document.render(index, 1)
        with fitz.open(target) as pdf:
            pix = pdf[worker_page].get_pixmap(alpha=False)
            self.assertEqual(expected[:3], (pix.width, pix.height, pix.stride))
            self.assertTrue(expected[3] == pix.samples, "worker snapshot pixels differ")

    def test_service_reuses_private_copy_until_last_job_finishes(self):
        from pdfeditor.native_scene_service import SceneService, scene_launch
        from unittest.mock import Mock
        import threading
        service = SceneService.__new__(SceneService)
        service.lock = threading.RLock()
        service.directory = self.root
        service.jobs = {}
        service._used_slots = set()
        service.process = Mock()
        service.process.poll.return_value = None
        doc = Document(str(self.source), read_only=True, isolated=True)
        source = Path(doc._snapshot.path)
        jobs = []
        try:
            with patch("pdfeditor.paths.gpu_scene_worker_command", return_value=["worker", "--bridge"]), \
                    patch("pdfeditor.core.os.link", side_effect=PermissionError), \
                    patch.dict(os.environ, MUPDF_MT="1", LEAFLET_SCENE_SERVICE="1"):
                for i in range(2):
                    with scene_launch():
                        dest = str(self.root / f"page{i}.pdf")
                        self.assertEqual(doc.write_gpu_page_snapshot(1, dest), 1)
                        job = service.submit(["worker", dest, "--page", "1"])
                        jobs.append(job)
                        request = self.root / (job.identifier + ".req")
                        self.assertEqual(request.read_text().split("\0")[0], str(source))
        finally:
            doc.close()
        self.assertTrue(source.exists())
        service._complete(jobs[0], 1)
        self.assertTrue(source.exists())
        service._complete(jobs[1], 1)
        self.assertFalse(source.exists())

    def test_private_input_survives_document_close_and_preserves_page(self):
        doc = Document(str(self.source), read_only=True, isolated=True)
        target = self.root / "worker.pdf"
        try:
            page = doc.write_gpu_page_snapshot(1, target)
            self.assertEqual(page, 1)
            self.assertTrue(os.path.samefile(target, doc._snapshot.path))
            self.assert_pixels(doc, 1, target, page)
        finally:
            doc.close()
        result = self.root / "scene.pickle"
        self.assertEqual(main([str(target), str(result), "--page", str(page)]), 0)
        with result.open("rb") as stream:
            scene = pickle.load(stream)
        self.assertTrue(scene.supported)
        self.assertTrue(scene.compiled_packet)  # Page zero is deliberately empty.
        self.assertGreater(scene.command_count, 0)

    def test_edited_input_exports_current_page(self):
        doc = Document(str(self.source), isolated=True)
        try:
            doc._doc[1].draw_rect((40, 40, 80, 80), fill=(0, 0, 1))
            target = self.root / "edited.pdf"
            with patch("pdfeditor.core.os.link", side_effect=AssertionError):
                page = doc.write_gpu_page_snapshot(1, target)
            self.assertEqual(page, 0)
            self.assert_pixels(doc, 1, target, page)
        finally:
            doc.close()

    def test_reader_annotation_journal_only_requires_export_after_an_edit(self):
        doc = Document(str(self.source), read_only=True, annotations_enabled=True,
                       annotations_in_pdf=True)
        try:
            target = self.root / "unmodified.pdf"
            self.assertEqual(doc.write_gpu_page_snapshot(1, target), 1)
            self.assertTrue(os.path.samefile(target, doc._snapshot.path))
            doc.add_note(1, 80, 80, "worker preview")
            target = self.root / "annotated.pdf"
            self.assertEqual(doc.write_gpu_page_snapshot(1, target), 0)
            with fitz.open(target) as pdf:
                self.assertEqual(pdf[0].first_annot.info["content"], "worker preview")
        finally:
            doc.close()

    def test_link_failure_falls_back_without_changing_pixels(self):
        doc = Document(str(self.source), read_only=True, isolated=True)
        try:
            target = self.root / "fallback.pdf"
            with patch("pdfeditor.core.os.link", side_effect=OSError("unsupported")):
                page = doc.write_gpu_page_snapshot(1, target)
            self.assertEqual(page, 0)
            self.assert_pixels(doc, 1, target, page)
        finally:
            doc.close()

    def test_export_preserves_indirect_page_blending_space(self):
        source = self.root / "cmyk.pdf"
        with fitz.open(self.source) as pdf:
            group = pdf.get_new_xref()
            pdf.update_object(group, '<< /S /Transparency /CS /DeviceCMYK /I true >>')
            pdf.xref_set_key(pdf[1].xref, 'Group', f'{group} 0 R')
            pdf.save(source)
        doc = Document(str(source), read_only=True, isolated=True)
        try:
            target = self.root / "transparency.pdf"
            with patch("pdfeditor.core.os.link", side_effect=OSError("unsupported")):
                self.assertEqual(doc.write_gpu_page_snapshot(1, target), 0)
            self.assert_pixels(doc, 1, target, 0)
            with fitz.open(target) as snapshot:
                self.assertEqual(snapshot.xref_get_key(snapshot[0].xref, 'Group/CS'),
                                 ('name', '/DeviceCMYK'))
        finally:
            doc.close()

    def test_restored_edit_does_not_reuse_original_input(self):
        doc = Document(str(self.source), isolated=True)
        try:
            doc._doc[1].draw_rect((40, 40, 80, 80), fill=(0, 1, 0))
            doc.restore(doc.snapshot())
            self.assertFalse(doc._doc.is_dirty)
            target = self.root / "restored.pdf"
            with patch("pdfeditor.core.os.link", side_effect=AssertionError):
                page = doc.write_gpu_page_snapshot(1, target)
            self.assertEqual(page, 0)
            self.assert_pixels(doc, 1, target, page)
        finally:
            doc.close()

    def test_encrypted_input_exports_authenticated_page(self):
        protected = self.root / "protected.pdf"
        with fitz.open(self.source) as pdf:
            pdf.save(protected, encryption=fitz.PDF_ENCRYPT_AES_256,
                     owner_pw="owner", user_pw="reader")
        doc = Document(str(protected), password="reader", read_only=True, isolated=True)
        try:
            target = self.root / "decrypted.pdf"
            with patch("pdfeditor.core.os.link", side_effect=AssertionError):
                page = doc.write_gpu_page_snapshot(1, target)
            self.assertEqual(page, 0)
            self.assert_pixels(doc, 1, target, page)
        finally:
            doc.close()


if __name__ == "__main__":
    unittest.main()
