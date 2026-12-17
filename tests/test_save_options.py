import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import pymupdf as fitz

from pdfeditor.core import Document
from pdfeditor import editor_objects


class SaveCleanupTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.path = Path(self.directory.name) / "source.pdf"
        with fitz.open() as pdf:
            pdf.new_page(width=240, height=300).insert_text((20, 40), "Keep visible text")
            pdf.set_metadata({"title": "Private title", "author": "Private author"})
            info = int(pdf.xref_get_key(-1, "Info")[1].split()[0])
            pdf.xref_set_key(info, "PrivateCustomKey", fitz.get_pdf_str("Custom secret"))
            pdf.set_xml_metadata('<x:xmpmeta xmlns:x="adobe:ns:meta/"><secret>Private XMP</secret></x:xmpmeta>')
            pdf[0].add_text_annot((180, 180), "Keep note")
            pdf.embfile_add("keep.txt", b"Keep attachment")
            pdf.save(self.path)
        self.original = self.path.read_bytes()

    def document(self, isolated):
        doc = Document(str(self.path), isolated=isolated)
        self.addCleanup(doc.close)
        editor_objects.create(doc, 0, "rectangle", (30, 80, 100, 120))
        return doc

    def test_options_are_independent_and_preserve_rendered_content(self):
        for isolated in (False, True):
            for metadata, editing in ((False, False), (True, False), (False, True), (True, True)):
                with self.subTest(isolated=isolated, metadata=metadata, editing=editing):
                    doc = self.document(isolated)
                    before = doc._doc[0].get_pixmap().samples
                    target = self.path.with_name(f"copy-{isolated}-{metadata}-{editing}.pdf")
                    doc.save_as(target, remove_metadata=metadata, remove_editing_data=editing)
                    with fitz.open(target) as pdf:
                        self.assertEqual(pdf[0].get_pixmap().samples, before)
                        self.assertEqual(pdf.metadata["author"], "" if metadata else "Private author")
                        self.assertEqual(bool(pdf.get_xml_metadata()), not metadata)
                        self.assertEqual(pdf.xref_get_key(-1, "Info")[0] == "null", metadata)
                        self.assertEqual(pdf.xref_get_key(pdf[0].xref, "SPDFObjects")[0] == "null", editing)
                        self.assertEqual(pdf.embfile_get("keep.txt"), b"Keep attachment")
                        self.assertEqual(next(pdf[0].annots()).info["content"], "Keep note")
                    self.assertEqual(doc._doc.metadata["author"], "" if metadata else "Private author")
                    self.assertEqual(bool(editor_objects.objects(doc, 0)), not editing)
                    # Normal Save must not reintroduce information removed on Save As.
                    doc.save_as(target)
                    with fitz.open(target) as pdf:
                        self.assertEqual(pdf.metadata["author"], "" if metadata else "Private author")
                    self.assertEqual(self.path.read_bytes(), self.original)

    def test_same_path_cleanup_succeeds_without_leaving_temporary_files(self):
        for isolated in (False, True):
            with self.subTest(isolated=isolated):
                self.path.write_bytes(self.original)
                doc = self.document(isolated)
                doc.save_as(self.path, remove_metadata=True, remove_editing_data=True)
                self.assertEqual(doc._doc.metadata["author"], "")
                self.assertEqual(editor_objects.objects(doc, 0), [])
                with fitz.open(self.path) as pdf:
                    self.assertEqual(pdf.get_xml_metadata(), "")
                    self.assertEqual(pdf.xref_get_key(pdf[0].xref, "SPDFObjects")[0], "null")
                self.assertFalse(list(self.path.parent.glob(".leaflet-*.pdf")))
                doc.close()

    def test_destination_failure_preserves_live_information_and_source(self):
        replace = os.replace
        for isolated in (False, True):
            with self.subTest(isolated=isolated):
                doc = self.document(isolated)
                def fail_destination(source, target):
                    if os.path.normcase(os.path.abspath(target)) == os.path.normcase(os.path.abspath(self.path)):
                        raise PermissionError("destination locked")
                    return replace(source, target)
                with patch("pdfeditor.core.os.replace", side_effect=fail_destination):
                    with self.assertRaises(PermissionError):
                        doc.save_as(self.path, remove_metadata=True, remove_editing_data=True)
                self.assertEqual(self.path.read_bytes(), self.original)
                self.assertEqual(doc._doc.metadata["author"], "Private author")
                self.assertTrue(doc._doc.get_xml_metadata())
                self.assertTrue(editor_objects.objects(doc, 0))
                self.assertFalse(list(self.path.parent.glob(".leaflet-*.pdf")))

    def test_encryption_and_password_are_preserved(self):
        protected = self.path.with_name("protected.pdf")
        with fitz.open(self.path) as pdf:
            pdf.save(protected, encryption=fitz.PDF_ENCRYPT_AES_256,
                     owner_pw="owner", user_pw="reader", permissions=fitz.PDF_PERM_MODIFY)
        doc = Document(str(protected), password="owner", isolated=True)
        self.addCleanup(doc.close)
        target = self.path.with_name("clean-encrypted.pdf")
        doc.save_as(target, remove_metadata=True)
        with fitz.open(target) as pdf:
            self.assertTrue(pdf.needs_pass)
            self.assertTrue(pdf.authenticate("reader"))
            self.assertEqual(pdf.metadata["author"], "")
            self.assertEqual(pdf.get_xml_metadata(), "")


class SaveOptionsDialogTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
        from PyQt5.QtWidgets import QApplication
        cls.app = QApplication.instance() or QApplication([])

    def test_defaults_choices_and_cancellation(self):
        from PyQt5.QtWidgets import QCheckBox, QComboBox, QDialog
        from pdfeditor.save_options import choose_save_options
        def accept(dialog):
            choices = dialog.findChildren(QCheckBox)
            self.assertEqual([box.isChecked() for box in choices], [False, False, True, False])
            dpi_combo = dialog.findChild(QComboBox, "saveAsImageDpi")
            self.assertIsNotNone(dpi_combo)
            self.assertFalse(dpi_combo.isEnabled())
            self.assertEqual(dpi_combo.currentData(), 200)
            choices[1].setChecked(True)
            return QDialog.Accepted
        with patch.object(QDialog, "exec_", accept):
            self.assertEqual(choose_save_options(None), (False, True, True, None))
        with patch.object(QDialog, "exec_", return_value=QDialog.Rejected):
            self.assertIsNone(choose_save_options(None))

    def test_rasterize_option_toggles_dpi_and_mutually_exclusive_choices(self):
        from PyQt5.QtWidgets import QCheckBox, QComboBox, QDialog
        from pdfeditor.save_options import choose_save_options
        def accept(dialog):
            choices = dialog.findChildren(QCheckBox)
            illustrator = dialog.findChild(QCheckBox, "illustratorCompatibleSave")
            rasterize = dialog.findChild(QCheckBox, "saveAsImagePdf")
            dpi_combo = dialog.findChild(QComboBox, "saveAsImageDpi")
            rasterize.setChecked(True)
            self.assertTrue(dpi_combo.isEnabled())
            self.assertFalse(choices[1].isEnabled())
            self.assertFalse(illustrator.isEnabled())
            dpi_combo.setCurrentIndex(2)
            self.assertEqual(dpi_combo.currentData(), 300)
            return QDialog.Accepted
        with patch.object(QDialog, "exec_", accept):
            self.assertEqual(choose_save_options(None), (False, False, None, 300))

    def test_rasterize_disabled_for_encrypted_and_reader_mode_hides_editing(self):
        from PyQt5.QtWidgets import QCheckBox, QDialog
        from pdfeditor.save_options import choose_save_options
        def inspect_encrypted(dialog):
            rasterize = dialog.findChild(QCheckBox, "saveAsImagePdf")
            self.assertFalse(rasterize.isEnabled())
            return QDialog.Accepted
        with patch.object(QDialog, "exec_", inspect_encrypted):
            self.assertEqual(choose_save_options(None, allow_rasterize=False), (False, False, True, None))

        def inspect_reader(dialog):
            choices = dialog.findChildren(QCheckBox)
            self.assertEqual(len(choices), 2)
            choices[1].setChecked(True)
            return QDialog.Accepted
        with patch.object(QDialog, "exec_", inspect_reader):
            self.assertEqual(
                choose_save_options(None, reader_mode=True, show_illustrator=False),
                (False, False, None, 200),
            )

    def test_illustrator_only_dialog_preserves_other_information(self):
        from PyQt5.QtWidgets import QCheckBox, QDialog
        from pdfeditor.save_options import choose_save_options
        def accept(dialog):
            choices = dialog.findChildren(QCheckBox)
            self.assertEqual(len(choices), 1)
            self.assertTrue(choices[0].isChecked())
            choices[0].setChecked(False)
            return QDialog.Accepted
        with patch.object(QDialog, "exec_", accept):
            self.assertEqual(choose_save_options(None, compatibility_only=True), (False, False, False))

    def test_illustrator_option_uses_selected_ui_language(self):
        from PyQt5.QtWidgets import QCheckBox, QDialog
        from pdfeditor.i18n import set_language
        from pdfeditor.save_options import choose_save_options
        try:
            for language, expected, expected_img in (
                ("en", "Illustrator-compatible save", "Save pages as images"),
                ("ko", "Illustrator 호환 저장", "그림으로 저장"),
            ):
                set_language(language)
                def inspect(dialog):
                    choice = dialog.findChild(QCheckBox, "illustratorCompatibleSave")
                    rasterize = dialog.findChild(QCheckBox, "saveAsImagePdf")
                    self.assertTrue(choice.text().startswith(expected))
                    self.assertTrue(rasterize.text().startswith(expected_img))
                    return QDialog.Rejected
                with patch.object(QDialog, "exec_", inspect):
                    self.assertIsNone(choose_save_options(None))
        finally:
            set_language("en")


class IllustratorSaveUITests(unittest.TestCase):
    from tests import test_editor_workspace as _fixtures
    setUpClass = classmethod(_fixtures.EditorWorkspaceTests.setUpClass.__func__)
    tearDownClass = classmethod(_fixtures.EditorWorkspaceTests.tearDownClass.__func__)
    setUp = _fixtures.EditorWorkspaceTests.setUp
    tearDown = _fixtures.EditorWorkspaceTests.tearDown
    settle = _fixtures.EditorWorkspaceTests.settle
    open_editor = _fixtures.EditorWorkspaceTests.open_editor

    def add_private_data(self, tab):
        tab.doc._doc.xref_set_key(tab.doc._doc.pdf_catalog(), "PieceInfo",
                                 "<< /Illustrator << /Private (Original AI editing data) >> >>")
        tab.mark_dirty()

    def test_normal_save_cancel_preserves_source_and_pending_information(self):
        from pdfeditor.save_options_core import has_illustrator_editing_data
        tab = self.open_editor()
        self.add_private_data(tab)
        with patch("pdfeditor.annots.choose_save_options", return_value=None) as choice:
            self.assertFalse(tab.save())
        choice.assert_called_once_with(tab, compatibility_only=True)
        self.assertEqual(self.path.read_bytes(), self.original)
        self.assertTrue(tab._dirty)
        self.assertTrue(has_illustrator_editing_data(tab.doc._doc))

    def test_normal_save_respects_opt_out_then_checked_cleanup(self):
        from pdfeditor.save_options_core import has_illustrator_editing_data
        tab = self.open_editor()
        self.add_private_data(tab)
        with patch("pdfeditor.annots.choose_save_options", return_value=(False, False, False)):
            self.assertTrue(tab.save())
        self.assertTrue(has_illustrator_editing_data(tab.doc._doc))
        with patch("pdfeditor.annots.choose_save_options", return_value=(False, False, True)):
            self.assertTrue(tab.save())
        self.assertFalse(has_illustrator_editing_data(tab.doc._doc))

    def test_save_as_forwards_checked_option(self):
        from pdfeditor.save_options_core import has_illustrator_editing_data
        tab = self.open_editor()
        self.add_private_data(tab)
        target = self.path.with_name("compatible-copy.pdf")
        with patch("pdfeditor.annots.QFileDialog.getSaveFileName", return_value=(str(target), "PDF")), \
                patch("pdfeditor.annots.choose_save_options", return_value=(False, False, True)):
            self.assertTrue(tab.save_as_dialog())
        self.assertFalse(has_illustrator_editing_data(tab.doc._doc))
        self.assertEqual(self.path.read_bytes(), self.original)

    def test_reader_shows_compatibility_only_and_respects_opt_out(self):
        from pdfeditor.save_options_core import has_illustrator_editing_data
        window = self.module.new_window(str(self.path), workspace_mode="reader")
        self.settle()
        tab = window._tabs.currentWidget()
        self.add_private_data(tab)
        tab.doc.add_note(0, 100, 100, "Reader note")
        with patch("pdfeditor.annots.choose_save_options", return_value=(False, False, False)) as choice:
            self.assertTrue(tab.save())
        choice.assert_called_once_with(tab, compatibility_only=True)
        self.assertTrue(has_illustrator_editing_data(tab.doc._doc))
        self.assertTrue(tab.read_only)


class RasterizeSaveTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)
        self.path = self.root / "source.pdf"
        with fitz.open() as pdf:
            p0 = pdf.new_page(width=240, height=320)
            p0.insert_text((24, 48), "Editable secret text", fontsize=14)
            p0.draw_rect(fitz.Rect(20, 80, 120, 140), color=(0, 0, 1), fill=(0.8, 0.9, 1.0))
            p0.add_text_annot((180, 180), "Note content")
            p0.set_rotation(90)
            pdf.new_page(width=200, height=260).insert_text((20, 40), "Second page")
            pdf.set_toc([[1, "Section One", 1], [1, "Section Two", 2]])
            pdf.set_metadata({"title": "Sample Title", "author": "Sample Author"})
            pdf.set_xml_metadata('<x:xmpmeta xmlns:x="adobe:ns:meta/"><secret>XMP</secret></x:xmpmeta>')
            pdf.embfile_add("keep.txt", b"Attachment bytes")
            pdf.xref_set_key(pdf.pdf_catalog(), "PieceInfo",
                             "<< /Illustrator << /Private (AI private) >> >>")
            pdf.save(self.path)
        self.original = self.path.read_bytes()

    def _open_editable(self, isolated):
        doc = Document(str(self.path), isolated=isolated)
        self.addCleanup(doc.close)
        editor_objects.create(doc, 0, "rectangle", (30, 160, 90, 200))
        return doc

    def test_separate_rasterized_save_flattens_content_and_preserves_live_document(self):
        from pdfeditor.save_options_core import has_illustrator_editing_data
        for isolated in (False, True):
            for remove_meta in (False, True):
                with self.subTest(isolated=isolated, remove_metadata=remove_meta):
                    doc = self._open_editable(isolated)
                    target = self.root / f"flat-{isolated}-{remove_meta}.pdf"
                    doc.save_as(target, remove_metadata=remove_meta, rasterize_dpi=150)
                    with fitz.open(target) as saved:
                        self.assertEqual(saved.page_count, 2)
                        self.assertAlmostEqual(saved[0].rect.width, 320.0, delta=0.5)
                        self.assertAlmostEqual(saved[0].rect.height, 240.0, delta=0.5)
                        self.assertEqual(saved[0].rotation, 0)
                        for page in saved:
                            self.assertEqual(page.get_text("text").strip(), "")
                            self.assertEqual(page.get_drawings(), [])
                            self.assertEqual(list(page.annots()), [])
                            self.assertEqual(len(page.get_images(full=True)), 1)
                            self.assertEqual(saved.xref_get_key(page.xref, "SPDFObjects")[0], "null")
                        self.assertEqual(saved.embfile_names(), [])
                        self.assertFalse(has_illustrator_editing_data(saved))
                        self.assertEqual(saved.get_toc(True), [[1, "Section One", 1], [1, "Section Two", 2]])
                        if remove_meta:
                            self.assertEqual(saved.metadata["author"], "")
                            self.assertEqual(saved.xref_get_key(-1, "Info")[0], "null")
                            self.assertEqual(saved.get_xml_metadata(), "")
                        else:
                            self.assertEqual(saved.metadata["author"], "Sample Author")
                    # Open document & source file stay completely editable and unchanged
                    self.assertEqual(os.path.abspath(doc.path), os.path.abspath(str(self.path)))
                    self.assertIn("Editable secret text", doc._doc[0].get_text())
                    self.assertTrue(editor_objects.objects(doc, 0))
                    self.assertTrue(has_illustrator_editing_data(doc._doc))
                    self.assertEqual(self.path.read_bytes(), self.original)

    def test_same_path_rasterized_overwrite_updates_live_document(self):
        for isolated in (False, True):
            with self.subTest(isolated=isolated):
                self.path.write_bytes(self.original)
                doc = self._open_editable(isolated)
                doc.save_as(self.path, rasterize_dpi=150)
                with fitz.open(self.path) as saved:
                    self.assertEqual(saved.page_count, 2)
                    self.assertEqual(saved[0].get_text("text").strip(), "")
                    self.assertEqual(len(saved[0].get_images(full=True)), 1)
                self.assertEqual(doc._doc[0].get_text("text").strip(), "")
                # Subsequent normal save stays rasterized
                copy_after = self.root / f"resaved-{isolated}.pdf"
                doc.save_as(copy_after)
                with fitz.open(copy_after) as resaved:
                    self.assertEqual(resaved[0].get_text("text").strip(), "")
                    self.assertEqual(len(resaved[0].get_images(full=True)), 1)
                self.assertFalse(list(self.root.glob(".spdf-*")))
                self.assertFalse(list(self.root.glob("*.bak")))
                doc.close()

    def test_reader_export_image_pdf_flattens_annotations_and_rejects_same_path(self):
        doc = Document(str(self.path), read_only=True, annotations_enabled=True,
                       annotations_in_pdf=True, isolated=True)
        self.addCleanup(doc.close)
        doc.add_note(0, 80, 100, "Reader note")
        with self.assertRaises(ValueError):
            doc.export_image_pdf(self.path, dpi=200)
        target = self.root / "reader-flat.pdf"
        doc.export_image_pdf(target, dpi=150, remove_metadata=True)
        with fitz.open(target) as saved:
            self.assertEqual(saved.page_count, 2)
            self.assertEqual(saved[0].get_text("text").strip(), "")
            self.assertEqual(list(saved[0].annots()), [])
            self.assertEqual(len(saved[0].get_images(full=True)), 1)
            self.assertEqual(saved.metadata["author"], "")
        self.assertEqual(self.path.read_bytes(), self.original)
        self.assertEqual(os.path.abspath(doc.path), os.path.abspath(str(self.path)))

    def test_password_protected_pdf_rejects_rasterized_save(self):
        protected = self.root / "protected.pdf"
        with fitz.open(self.path) as pdf:
            pdf.save(protected, encryption=fitz.PDF_ENCRYPT_AES_256,
                     owner_pw="owner", user_pw="reader", permissions=fitz.PDF_PERM_MODIFY)
        doc = Document(str(protected), password="owner", isolated=True)
        self.addCleanup(doc.close)
        target = self.root / "should-not-exist.pdf"
        with self.assertRaises(PermissionError):
            doc.save_as(target, rasterize_dpi=200)
        with self.assertRaises(PermissionError):
            doc.export_image_pdf(target, dpi=200)
        self.assertFalse(target.exists())

    def test_progress_cancellation_aborts_cleanly(self):
        doc = self._open_editable(True)
        target = self.root / "cancelled.pdf"
        seen = []

        def cancel_on_second(done, total):
            seen.append((done, total))
            return done < 1

        from pdfeditor.save_options_core import RasterizeCancelledError
        with self.assertRaises(RasterizeCancelledError):
            doc.save_as(target, rasterize_dpi=150, progress=cancel_on_second)
        self.assertFalse(target.exists())
        self.assertFalse(list(self.root.glob(".spdf-*")))
        self.assertEqual(seen, [(0, 2), (1, 2)])

    def test_oversized_page_clamps_raster_dimensions(self):
        from pdfeditor.save_options_core import MAX_RASTERIZE_DIMENSION, MAX_RASTERIZE_PIXELS, rasterize_pdf_document
        poster = self.root / "poster.pdf"
        out_path = self.root / "poster-flat.pdf"
        with fitz.open() as pdf:
            page = pdf.new_page(width=5000, height=5000)
            page.insert_text((100, 100), "Huge poster")
            rasterize_pdf_document(pdf, out_path, dpi=300)
        with fitz.open(out_path) as saved:
            img = saved.extract_image(saved[0].get_images(full=True)[0][0])
            self.assertLessEqual(max(img["width"], img["height"]), MAX_RASTERIZE_DIMENSION)
            self.assertLessEqual(img["width"] * img["height"], MAX_RASTERIZE_PIXELS + 8192)


class RasterizeSaveUITests(unittest.TestCase):
    from tests import test_editor_workspace as _fixtures
    setUpClass = classmethod(_fixtures.EditorWorkspaceTests.setUpClass.__func__)
    tearDownClass = classmethod(_fixtures.EditorWorkspaceTests.tearDownClass.__func__)
    setUp = _fixtures.EditorWorkspaceTests.setUp
    tearDown = _fixtures.EditorWorkspaceTests.tearDown
    settle = _fixtures.EditorWorkspaceTests.settle
    open_editor = _fixtures.EditorWorkspaceTests.open_editor

    def test_editor_separate_rasterized_save_keeps_open_path_and_dirty_state(self):
        tab = self.open_editor()
        tab.doc.add_text_box(0, (72, 120), "Unsaved box")
        tab.mark_dirty()
        target = self.path.with_name("flat-export.pdf")
        with patch("pdfeditor.annots.QFileDialog.getSaveFileName", return_value=(str(target), "PDF")), \
                patch("pdfeditor.annots.choose_save_options", return_value=(False, False, None, 150)):
            self.assertTrue(tab.save_as_dialog())
        self.assertTrue(target.exists())
        with fitz.open(target) as saved:
            self.assertEqual(saved[0].get_text("text").strip(), "")
            self.assertEqual(len(saved[0].get_images(full=True)), 1)
        self.assertEqual(os.path.abspath(tab.doc.path), os.path.abspath(str(self.path)))
        self.assertTrue(tab._dirty)

    def test_editor_same_path_rasterized_overwrite_confirms_and_reloads(self):
        from PyQt5.QtWidgets import QMessageBox
        tab = self.open_editor()
        tab.mark_dirty()
        with patch("pdfeditor.annots.QFileDialog.getSaveFileName", return_value=(str(self.path), "PDF")), \
                patch("pdfeditor.annots.choose_save_options", return_value=(False, False, None, 150)), \
                patch("pdfeditor.annots.QMessageBox.question", return_value=QMessageBox.No):
            self.assertFalse(tab.save_as_dialog())
        self.assertEqual(self.path.read_bytes(), self.original)

        with patch("pdfeditor.annots.QFileDialog.getSaveFileName", return_value=(str(self.path), "PDF")), \
                patch("pdfeditor.annots.choose_save_options", return_value=(False, False, None, 150)), \
                patch("pdfeditor.annots.QMessageBox.question", return_value=QMessageBox.Yes):
            self.assertTrue(tab.save_as_dialog())
        self.assertFalse(tab._dirty)
        self.assertEqual(tab._undo_stack, [])
        with fitz.open(self.path) as saved:
            self.assertEqual(saved[0].get_text("text").strip(), "")
            self.assertEqual(len(saved[0].get_images(full=True)), 1)

    def test_reader_rasterized_save_exports_new_file_and_blocks_same_path(self):
        window = self.module.new_window(str(self.path), workspace_mode="reader")
        self.settle()
        tab = window._tabs.currentWidget()
        with patch("pdfeditor.annots.QFileDialog.getSaveFileName", return_value=(str(self.path), "PDF")), \
                patch("pdfeditor.annots.choose_save_options", return_value=(False, False, None, 200)), \
                patch("pdfeditor.annots.QMessageBox.warning") as warn:
            self.assertFalse(tab.save_as_dialog())
        warn.assert_called_once()
        self.assertEqual(self.path.read_bytes(), self.original)

        target = self.path.with_name("reader-flat-ui.pdf")
        with patch("pdfeditor.annots.QFileDialog.getSaveFileName", return_value=(str(target), "PDF")), \
                patch("pdfeditor.annots.choose_save_options", return_value=(True, False, None, 150)):
            self.assertTrue(tab.save_as_dialog())
        self.assertTrue(target.exists())
        with fitz.open(target) as saved:
            self.assertEqual(saved[0].get_text("text").strip(), "")
            self.assertEqual(len(saved[0].get_images(full=True)), 1)
        self.assertEqual(os.path.abspath(tab.doc.path), os.path.abspath(str(self.path)))
