import gc
import importlib.util
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import Mock, patch


@unittest.skipUnless(importlib.util.find_spec("PyQt5"), "PyQt5 required")
class EditorWorkspaceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
        from PyQt5.QtWidgets import QApplication
        cls.application = QApplication.instance() or QApplication([])
        cls.application.setQuitOnLastWindowClosed(False)

    @classmethod
    def tearDownClass(cls):
        from PyQt5.QtCore import QCoreApplication, QEvent
        # Dispose Qt-owned editor objects while QApplication is still alive.
        gc.collect()
        QCoreApplication.sendPostedEvents(None, QEvent.DeferredDelete)
        cls.application.processEvents()
        gc.collect()

    def setUp(self):
        import fitz
        from pdfeditor import app, settings
        from pdfeditor.i18n import set_language
        set_language("en")
        self.module = app
        self.directory = tempfile.TemporaryDirectory()
        root = Path(self.directory.name)
        self.path = root / "pages.pdf"
        with fitz.open() as pdf:
            for index in range(45):
                page = pdf.new_page(width=280, height=400)
                page.insert_text((35, 60), "Page %02d" % (index + 1), fontsize=20)
                page.draw_rect((35, 90, 240, 330), fill=(.8, .9, 1))
            pdf.save(self.path)
        self.original = self.path.read_bytes()
        self.dialogs = []
        self.patchers = [patch.object(settings, "PATH", str(root / "settings.json")),
                         patch("pdfeditor.paths.user_data_dir", return_value=str(root)),
                         patch.object(settings, "_OLD_PATH", str(root / "absent")),
                         patch.object(settings, "_installer_ui_language", return_value="en"),
                         patch.object(app, "_app_windows", [])]
        for patcher in self.patchers:
            patcher.start()

    def tearDown(self):
        for dialog in self.dialogs:
            dialog.close()
        windows = list(self.module._app_windows)
        for window in windows:
            for index in range(window._tabs.count()):
                window._tabs.widget(index)._dirty = False
            window.close()
        self.settle()
        from PyQt5.QtCore import QCoreApplication, QEvent
        from PyQt5.QtTest import QTest
        QTest.qWait(25)
        for window in windows:
            window.deleteLater()
        QCoreApplication.sendPostedEvents(None, QEvent.DeferredDelete)
        self.application.processEvents()
        for patcher in reversed(self.patchers):
            patcher.stop()
        # Windows can keep a cache file locked until the last in-flight
        # thumbnail transaction closes, even after the dialog has closed.
        for attempt in range(41):
            try:
                self.directory.cleanup()
                break
            except PermissionError:
                if attempt == 40:
                    raise
                QTest.qWait(50)

    def settle(self):
        for _ in range(6):
            self.application.processEvents()

    def open_editor(self):
        self.window = self.module.new_window(str(self.path), workspace_mode="editor", standalone=True)
        self.window.resize(1080, 800)
        self.settle()
        return self.window._tabs.currentWidget()

    def open_organizer(self, tab):
        from pdfeditor.page_organizer import PageOrganizerDialog
        dialog = PageOrganizerDialog(tab, grid=True)
        self.dialogs.append(dialog)
        dialog.show()
        self.settle()
        return dialog, dialog.panel

    def test_paragraph_drag_overflow_apply_undo_redo(self):
        from PyQt5.QtCore import QPointF, Qt
        from PyQt5.QtTest import QTest
        tab = self.open_editor()
        tab.open_page_editor()
        tab.doc._doc[0].insert_text((35, 80), 'Second line', fontsize=12)
        tab._show_edit_boxes()
        before = tab.doc._doc[0].get_text()
        tab.view.canvas.drag_finished.emit(QPointF(30, 35), QPointF(160, 85))
        session = tab._inline_text
        self.assertIn('Page 01\nSecond line', session.input.text())
        session.input.setText('Replacement paragraph')
        session.font.setCurrentIndex(1)
        session.unify.setChecked(True)
        session.height.setValue(.5)
        self.assertFalse(session.commit())
        self.assertEqual(tab.doc._doc[0].get_text(), before)
        session.width.setValue(70)
        session.size.setValue(12)
        session.fit_height()
        self.assertGreater(session.height.value(), .5)
        QTest.keyClick(session.input, Qt.Key_Return)
        self.assertIs(tab._inline_text, session)
        self.assertIn('\n', session.input.text())
        session.input.setText('Replacement paragraph')
        self.assertTrue(session.validate())
        self.assertFalse(session.preview.pixmap().isNull())
        self.assertTrue(session.commit())
        self.assertIn('Replacement paragraph', tab.doc._doc[0].get_text())
        self.assertNotIn('Second line', tab.doc._doc[0].get_text())
        tab.undo()
        self.assertEqual(tab.doc._doc[0].get_text(), before)
        tab.redo()
        self.assertIn('Replacement paragraph', tab.doc._doc[0].get_text())

    def test_ctrl_enter_replaces_fragmented_line_in_original_box(self):
        from PyQt5.QtCore import QPointF, Qt
        from PyQt5.QtTest import QTest
        tab = self.open_editor()
        tab.open_page_editor()
        page = tab.doc._doc[0]
        page.insert_text((35, 80), 'First', fontsize=12)
        page.insert_text((62, 80), 'word', fontsize=12)
        tab._show_edit_boxes()
        tab.edit_span_at(QPointF(40, 75))
        session = tab._inline_text
        box = session.bbox
        before = tab.doc._doc[0].get_text()
        session.input.setText('Edited')
        QTest.keyClick(session.input, Qt.Key_Return, Qt.ControlModifier)
        self.assertIsNone(tab._inline_text)
        self.assertIn('Edited', tab.doc._doc[0].get_text())
        self.assertNotIn('First word', tab.doc._doc[0].get_text())
        span = next(span for span in tab.doc.spans(0) if span['text'] == 'Edited')
        self.assertAlmostEqual(span['size'], 12)
        self.assertLessEqual(span['bbox'][3], box[3] + .05)
        tab.undo()
        self.assertEqual(tab.doc._doc[0].get_text(), before)
        tab.redo()
        self.assertIn('Edited', tab.doc._doc[0].get_text())

    def test_date_digit_edit_preserves_mixed_label_without_unifying_fonts(self):
        from PyQt5.QtCore import QPointF, Qt
        from PyQt5.QtTest import QTest
        tab = self.open_editor()
        tab.open_page_editor()
        page = tab.doc._doc[0]
        page.insert_text((35, 80), 'Date:', fontsize=9, fontname='hebo')
        page.insert_text((60, 80), '2026/10/03', fontsize=9, fontname='helv')
        tab._show_edit_boxes()
        tab.edit_span_at(QPointF(65, 77))
        session = tab._inline_text
        self.assertTrue(session.region['mixed'])
        self.assertFalse(session.unify.isChecked())
        label = next(span for span in tab.doc.spans(0) if span['text'] == 'Date:')
        original_date = next(span for span in tab.doc.spans(0) if '2026/10/03' in span['text'])
        session.input.setText(session.input.text().replace('2026/10/03', '2026/10/02'))
        self.assertTrue(session.validate())
        QTest.keyClick(session.input, Qt.Key_Return, Qt.ControlModifier)
        self.assertIsNone(tab._inline_text)
        self.assertIn(label, tab.doc.spans(0))
        date = next(span for span in tab.doc.spans(0) if '2026/10/02' in span['text'])
        self.assertEqual(date['size'], original_date['size'])
        self.assertEqual(date['origin'], original_date['origin'])
        tab.undo()
        self.assertIn('2026/10/03', tab.doc._doc[0].get_text())
        tab.redo()
        self.assertIn('2026/10/02', tab.doc._doc[0].get_text())

    def test_fragment_click_and_rotated_paragraph_selection(self):
        import fitz
        from PyQt5.QtCore import QPointF
        tab = self.open_editor()
        tab.open_page_editor()
        page = tab.doc._doc[0]
        page.insert_text((35, 80), 'First', fontsize=12)
        page.insert_text((62, 80), 'word', fontsize=12, color=(1, 0, 0))
        page.set_rotation(90)
        tab._show_edit_boxes()
        point = fitz.Point(40, 75) * page.rotation_matrix
        tab.edit_span_at(QPointF(point.x, point.y))
        session = tab._inline_text
        self.assertEqual(session.input.text(), 'First word')
        session.input.setText('Edited')
        session.width.setValue(50)
        session.height.setValue(15)
        session.font.setCurrentIndex(1)
        self.assertFalse(session.validate())
        session.unify.setChecked(True)
        self.assertTrue(session.validate())
        session.cancel()
        self.assertIn('First', tab.doc._doc[0].get_text())
        self.assertFalse(tab._undo_stack)

    def test_inline_text_cancel_apply_font_and_undo(self):
        from PyQt5.QtCore import QPointF
        tab = self.open_editor()
        tab.open_page_editor()
        span = tab.doc.spans(0)[0]
        point = QPointF(span['bbox'][0]+1, span['bbox'][1]+1)
        before = tab.doc._doc[0].get_text()
        tab.edit_span_at(point)
        session = tab._inline_text
        self.assertIs(session.input.parent(), tab.view.viewport())
        self.assertTrue(session.input.isVisible())
        self.assertFalse(session.palette.isModal())
        session.input.setText('Cancelled')
        session.cancel()
        self.assertEqual(tab.doc._doc[0].get_text(), before)
        self.assertFalse(tab._undo_stack)
        tab.edit_span_at(point)
        session = tab._inline_text
        session.input.setText('Changed')
        session.font.setCurrentIndex(2)
        self.assertTrue(session.commit())
        self.assertIn('Changed', tab.doc._doc[0].get_text())
        self.assertIn('Times', tab.doc.spans(0)[0]['font'])
        self.assertEqual(len(tab._undo_stack), 1)
        tab.undo()
        self.assertEqual(tab.doc._doc[0].get_text(), before)

    def test_inline_text_page_change_commits_to_original_page(self):
        from PyQt5.QtCore import QPointF
        tab = self.open_editor()
        tab.open_page_editor()
        tab._add_text_box_at(QPointF(35, 365))
        tab._inline_text.input.setText('Inline page zero')
        tab.show_page(1)
        self.assertIsNone(tab._inline_text)
        self.assertIn('Inline page zero', tab.doc._doc[0].get_text())
        self.assertNotIn('Inline page zero', tab.doc._doc[1].get_text())

    def test_inline_text_failure_retains_input_for_correction(self):
        from PyQt5.QtCore import QPointF
        tab = self.open_editor()
        tab.open_page_editor()
        tab._add_text_box_at(QPointF(35, 365))
        session = tab._inline_text
        session.font.setCurrentIndex(1)
        session.input.setText('한글')
        with patch('pdfeditor.editing.QMessageBox.warning'):
            self.assertFalse(session.commit())
        self.assertIs(tab._inline_text, session)
        self.assertEqual(session.input.text(), '한글')
        self.assertFalse(tab._undo_stack)
        session.font.setCurrentIndex(0)
        self.assertTrue(session.commit())
        self.assertIn('한글', tab.doc._doc[0].get_text())

    def test_save_commits_active_inline_text(self):
        from PyQt5.QtCore import QPointF
        tab = self.open_editor()
        tab.open_page_editor()
        tab._add_text_box_at(QPointF(35, 365))
        tab._inline_text.input.setText('Saved inline')
        with patch.object(tab, '_save_document_file') as save:
            save.side_effect = lambda path: self.assertIn('Saved inline', tab.doc._doc[0].get_text())
            self.assertTrue(tab.save())
        self.assertIsNone(tab._inline_text)

    def test_binding_guides_are_undoable_and_dialog_previews(self):
        from PyQt5.QtTest import QSignalSpy
        from pdfeditor.binding_guides import add_guides
        from pdfeditor.binding_guide_dialog import BindingGuideDialog
        tab = self.open_editor()
        before = len(tab.doc._doc[0].get_drawings())
        dialog = BindingGuideDialog(tab.doc, 0, tab)
        self.dialogs.append(dialog)
        if dialog.image is None:
            self.assertTrue(QSignalSpy(dialog._raster_worker.ready).wait(8000))
        self.assertFalse(dialog.preview.pixmap().isNull())
        self.assertTrue(tab.apply_document_change(
            lambda: add_guides(tab.doc, [0], offset=30), structural=False))
        self.assertEqual(len(tab.doc._doc[0].get_drawings()), before+1)
        tab.undo()
        self.assertEqual(len(tab.doc._doc[0].get_drawings()), before)

    def test_object_property_and_mixed_history(self):
        from pdfeditor import editor_objects
        tab = self.open_editor()
        controller = tab._object_controller
        controller.add("rectangle")
        self.assertEqual(len(editor_objects.objects(tab.doc, 0)), 1)
        identity = controller.selected
        controller.fields[0].setValue(20)
        controller.apply()
        moved = editor_objects.objects(tab.doc, 0)[0]["rect"]
        self.assertAlmostEqual(moved[0], 20 * 72 / 25.4)
        tab._perform_text_edit(lambda: tab.doc._doc[0].insert_text((20, 50), "New text"))
        tab.undo()
        self.assertNotIn("New text", tab.doc._doc[0].get_text())
        self.assertEqual(editor_objects.objects(tab.doc, 0)[0]["rect"], moved)
        tab.undo()
        self.assertNotEqual(editor_objects.objects(tab.doc, 0)[0]["rect"], moved)
        tab.undo()
        self.assertEqual(editor_objects.objects(tab.doc, 0), [])
        tab.redo()
        self.assertEqual(editor_objects.objects(tab.doc, 0)[0]["id"], identity)
        tab.redo()
        self.assertEqual(editor_objects.objects(tab.doc, 0)[0]["rect"], moved)
        controller.selected = identity
        controller.refresh()
        count = len(tab._undo_stack)
        controller.apply()
        self.assertEqual(len(tab._undo_stack), count)

    def test_existing_image_selection_numeric_edit_and_undo_redo(self):
        import fitz
        from pdfeditor import editor_objects
        # Populate the original file, so undo also exercises an imported asset.
        with fitz.open(self.path) as pdf:
            pix = fitz.Pixmap(fitz.csRGB, fitz.IRect(0, 0, 20, 10), False)
            pix.clear_with(100)
            pdf[0].insert_image(fitz.Rect(40, 100, 140, 150), stream=pix.tobytes("png"))
            pdf.saveIncr()
        tab = self.open_editor()
        controller = tab._object_controller
        from PyQt5.QtCore import QPointF, QEvent, Qt
        from PyQt5.QtGui import QMouseEvent
        point = tab.view.mapFromScene(tab.view._page_transforms[0].map(QPointF(90, 125)))
        for kind, name in ((QEvent.MouseButtonPress, "mousePressEvent"),
                           (QEvent.MouseButtonRelease, "mouseReleaseEvent")):
            tab.view._forward_mouse(name, QMouseEvent(kind, QPointF(point),
                                   Qt.LeftButton, Qt.LeftButton, Qt.NoModifier))
        self.assertFalse(controller.active)
        self.assertTrue(controller.auto_selected)
        self.assertTrue(tab._edit_mode)
        controller.refresh()
        original = list(controller.current()["rect"])
        controller.fields[0].setValue(25.4)
        controller.fields[2].setValue(50.8)
        controller.apply()
        self.assertIsNotNone(controller.current())
        self.assertTrue(controller.auto_selected)
        self.assertAlmostEqual(controller.current()["rect"][0], 72, places=3)
        self.assertAlmostEqual(fitz.Rect(controller.current()["rect"]).width, 144, places=3)
        moved = list(controller.current()["rect"])
        tab.undo()
        self.assertEqual(editor_objects.objects(tab.doc, 0)[0]["rect"], original)
        tab.redo()
        self.assertEqual(editor_objects.objects(tab.doc, 0)[0]["rect"], moved)
        controller.selected = controller.items[0]["id"]
        controller.refresh()
        controller.delete()
        self.assertEqual(len(tab.doc._doc[0].get_image_info()), 0)
        tab.undo()
        self.assertEqual(len(tab.doc._doc[0].get_image_info()), 1)

    def test_save_as_cleanup_choices_and_cancel(self):
        from pdfeditor import editor_objects
        import fitz
        tab = self.open_editor()
        tab.doc._doc.set_metadata({"author": "Private author"})
        controller = tab._object_controller
        controller.add("rectangle")
        target = self.path.with_name("clean-copy.pdf")
        with patch("pdfeditor.annots.QFileDialog.getSaveFileName", return_value=(str(target), "PDF")), \
                patch("pdfeditor.annots.choose_save_options", return_value=None):
            self.assertFalse(tab.save_as_dialog())
        self.assertFalse(target.exists())
        self.assertEqual(tab.doc._doc.metadata["author"], "Private author")
        self.assertTrue(controller.current())
        with patch("pdfeditor.annots.QFileDialog.getSaveFileName", return_value=(str(target), "PDF")), \
                patch("pdfeditor.annots.choose_save_options", return_value=(True, True)):
            self.assertTrue(tab.save_as_dialog())
        self.assertIsNone(controller.current())
        self.assertEqual(editor_objects.objects(tab.doc, 0), [])
        self.assertEqual(tab.doc._doc.metadata["author"], "")
        with fitz.open(target) as pdf:
            self.assertEqual(pdf.metadata["author"], "")
            self.assertEqual(pdf.xref_get_key(pdf[0].xref, "SPDFObjects")[0], "null")
        self.assertEqual(self.path.read_bytes(), self.original)

    def test_automatic_objects_leave_text_and_blank_clicks_to_text_editor(self):
        from PyQt5.QtCore import QPointF, QEvent, Qt
        from PyQt5.QtGui import QMouseEvent
        import fitz
        tab = self.open_editor()
        controller = tab._object_controller
        # A scan covering the page must not swallow searchable text clicks.
        pix = fitz.Pixmap(fitz.csRGB, fitz.IRect(0, 0, 20, 10), False)
        pix.clear_with(100)
        tab.doc._doc[0].insert_image(tab.doc._doc[0].rect, stream=pix.tobytes("png"))
        tab.doc.invalidate_render()
        controller.refresh()
        text = fitz.Rect(tab._page_spans[0]["bbox"])
        def press(x, y):
            point = tab.view.mapFromScene(tab.view._page_transforms[0].map(QPointF(x, y)))
            return controller.mouse("mousePressEvent", QMouseEvent(
                QEvent.MouseButtonPress, QPointF(point), Qt.LeftButton, Qt.LeftButton, Qt.NoModifier))
        self.assertFalse(press((text.x0 + text.x1) / 2, (text.y0 + text.y1) / 2))
        self.assertTrue(press(180, 250))
        self.assertTrue(controller.auto_selected)
        self.assertFalse(press((text.x0 + text.x1) / 2, (text.y0 + text.y1) / 2))
        self.assertIsNone(controller.current())
        tab._note_mode = True
        self.assertFalse(press(180, 250))
        tab._note_mode = False
        tab.set_edit_mode(False)
        self.assertTrue(press(180, 250))
        from PyQt5.QtGui import QKeyEvent
        controller.preview = fitz.Rect(20, 20, 100, 100)
        tab.view.keyPressEvent(QKeyEvent(QEvent.KeyPress, Qt.Key_Escape, Qt.NoModifier))
        self.assertIsNone(controller.preview)
        point = tab.view.mapFromScene(tab.view._page_transforms[0].map(QPointF(180, 250)))
        self.assertTrue(controller.mouse("mouseReleaseEvent", QMouseEvent(
            QEvent.MouseButtonRelease, QPointF(point), Qt.LeftButton, Qt.NoButton, Qt.NoModifier)))
        tab.set_interaction_mode("hand")
        self.assertFalse(press(180, 250))

    def test_object_drag_preview_cancel_and_commit(self):
        from PyQt5.QtCore import QPointF, QEvent, Qt
        from PyQt5.QtGui import QMouseEvent
        from pdfeditor import editor_objects
        tab = self.open_editor()
        controller = tab._object_controller
        controller.add("rectangle")
        self.settle()
        item = controller.current()
        x0, y0, x1, y1 = item["rect"]
        view = tab.view
        def event(kind, dx=0):
            point = view.mapFromScene(view._page_transforms[0].map(QPointF((x0+x1)/2+dx, (y0+y1)/2)))
            return QMouseEvent(kind, QPointF(point), Qt.LeftButton, Qt.LeftButton, Qt.NoModifier)
        count = len(tab._undo_stack)
        controller.mouse("mousePressEvent", event(QEvent.MouseButtonPress))
        controller.mouse("mouseMoveEvent", event(QEvent.MouseMove, 20))
        self.assertIsNotNone(controller.preview)
        self.assertEqual(len(tab._undo_stack), count)
        self.assertEqual(editor_objects.objects(tab.doc, 0)[0]["rect"], item["rect"])
        controller.cancel()
        self.assertIsNone(controller.preview)
        controller.mouse("mousePressEvent", event(QEvent.MouseButtonPress))
        controller.mouse("mouseMoveEvent", event(QEvent.MouseMove, 20))
        controller.mouse("mouseReleaseEvent", event(QEvent.MouseButtonRelease, 20))
        self.assertEqual(len(tab._undo_stack), count + 1)
        self.assertNotEqual(editor_objects.objects(tab.doc, 0)[0]["rect"], item["rect"])
        tab.set_interaction_mode("hand")
        self.assertFalse(controller.active)

    def test_magnetic_drag_ctrl_toggle_commit_and_undo(self):
        import fitz
        from PyQt5.QtCore import QPointF, QEvent, Qt
        from PyQt5.QtGui import QKeyEvent, QMouseEvent
        from pdfeditor import editor_objects, settings
        tab = self.open_editor()
        controller = tab._object_controller
        pix = fitz.Pixmap(fitz.csRGB, fitz.IRect(0, 0, 20, 10), False)
        pix.clear_with(180)
        identity = editor_objects.create(tab.doc, 0, "image", (20, 110, 70, 150), image=pix.tobytes("png"))
        editor_objects.create(tab.doc, 0, "rectangle", (150, 180, 230, 240))
        controller.refresh()
        controller.selected = identity
        controller.activate()
        tab.set_zoom(1.0)
        self.settle()
        view = tab.view
        def event(kind, x, y, modifiers=Qt.NoModifier):
            point = view.mapFromScene(view._page_transforms[0].map(QPointF(x, y)))
            return QMouseEvent(kind, QPointF(point), Qt.LeftButton, Qt.LeftButton, modifiers)
        count = len(tab._undo_stack)
        controller.mouse("mousePressEvent", event(QEvent.MouseButtonPress, 45, 130))
        controller.mouse("mouseMoveEvent", event(QEvent.MouseMove, 123, 198))
        self.assertEqual(tuple(controller.preview), (100, 180, 150, 220))
        self.assertEqual(len(controller.guides), 2)
        self.assertEqual(len(tab._undo_stack), count)
        # Keys update an ongoing gesture even with no additional mouse movement.
        view.keyPressEvent(QKeyEvent(QEvent.KeyPress, Qt.Key_Control, Qt.ControlModifier))
        raw = tuple(controller.preview)
        self.assertAlmostEqual(raw[0], 98, delta=1)
        self.assertNotEqual(raw, (100, 180, 150, 220))
        self.assertEqual(len(controller.guides), 2)
        view.keyReleaseEvent(QKeyEvent(QEvent.KeyRelease, Qt.Key_Control, Qt.NoModifier))
        self.assertEqual(tuple(controller.preview), (100, 180, 150, 220))
        controller.snap_check.setChecked(False)
        self.assertFalse(controller.snap_action.isChecked())
        self.assertFalse(settings.object_snapping())
        self.assertEqual(controller.guides, [])
        self.assertEqual(tuple(controller.preview), raw)
        controller.snap_action.setChecked(True)
        self.assertTrue(controller.snap_check.isChecked())
        # CPU and GPU overlays use the same guide geometry.
        surface = Mock()
        controller.paint_native(surface)
        self.assertEqual(surface.fill_rect.call_count, 2)
        # Release with Ctrl must save the unsnapped position, in one undo step.
        controller.mouse("mouseReleaseEvent", event(QEvent.MouseButtonRelease, 123, 198, Qt.ControlModifier))
        self.assertEqual(tuple(controller.current()["rect"]), raw)
        self.assertEqual(controller.guides, [])
        self.assertEqual(len(tab._undo_stack), count + 1)
        tab.undo()
        self.assertEqual(controller.current()["rect"], [20, 110, 70, 150])
        tab.redo()
        self.assertEqual(tuple(controller.current()["rect"]), raw)
        self.assertEqual(self.path.read_bytes(), self.original)

    def test_magnetic_screen_tolerance_rotations_zoom_and_shift(self):
        import fitz
        from PyQt5.QtCore import Qt
        from pdfeditor import editor_objects
        tab = self.open_editor()
        controller = tab._object_controller
        identity = editor_objects.create(tab.doc, 0, "rectangle", (20, 110, 70, 150))
        editor_objects.create(tab.doc, 0, "rectangle", (150, 180, 230, 240))
        for rotation in (0, 90, 180, 270):
            tab.doc._doc[0].set_rotation(rotation)
            controller.refresh()
            controller.selected = identity
            controller.activate()
            for zoom in (.5, 1, 4):
                with self.subTest(rotation=rotation, zoom=zoom):
                    tab.set_zoom(zoom)
                    self.settle()
                    page = tab.doc._doc[0]
                    original = fitz.Rect(controller.current()["rect"])
                    # Set the same raw drag geometry through the controller helper.
                    from pdfeditor.object_snapping import SnapTargets
                    controller.drag = (fitz.Point(45, 130), original, None)
                    controller._snap_targets = SnapTargets([tuple(page.rect)] + [tuple(
                        fitz.Rect(peer["rect"]) * page.rotation_matrix)
                        for peer in controller.items if peer["id"] != identity])
                    self.assertAlmostEqual(controller._snap_tolerance()[0], 6 / zoom, places=4)
                    offset = 1 / zoom
                    pointer = fitz.Point(125 - offset, 200 - offset)
                    controller._update_drag(pointer, Qt.NoModifier)
                    self.assertEqual(tuple(controller.preview), (100, 180, 150, 220))
                    controller._update_drag(pointer, Qt.ControlModifier)
                    self.assertEqual(tuple(controller.preview), (
                        100 - offset, 180 - offset, 150 - offset, 220 - offset))
                    controller._update_drag(pointer, Qt.ShiftModifier)
                    preview = controller.preview * page.rotation_matrix
                    source = original * page.rotation_matrix
                    if rotation in (0, 180):
                        self.assertAlmostEqual(preview.y0, source.y0)
                        self.assertTrue(all(g.axis == 0 for g in controller.guides))
                    else:
                        self.assertAlmostEqual(preview.x0, source.x0)
                        self.assertTrue(all(g.axis == 1 for g in controller.guides))
                    controller.cancel()
                    self.assertEqual(controller.guides, [])

    def test_object_failed_edit_rolls_back(self):
        from pdfeditor import editor_objects
        tab = self.open_editor()
        controller = tab._object_controller
        with patch.object(editor_objects, "_write_data", side_effect=RuntimeError("failure")), \
                patch("pdfeditor.editing.QMessageBox.warning"):
            controller.add("rectangle")
        self.assertEqual(editor_objects.objects(tab.doc, 0), [])
        self.assertEqual(len(tab._undo_stack), 0)
        self.assertEqual(len(tab.doc._doc[0].get_drawings()), 1)

    def test_object_keyboard_focus_and_temporary_hand(self):
        from PyQt5.QtCore import Qt
        from PyQt5.QtTest import QTest
        tab = self.open_editor()
        controller = tab._object_controller
        controller.add("rectangle")
        self.settle()
        view = tab.view
        view.setFocus()
        self.settle()
        original = list(controller.current()["rect"])
        count = len(tab._undo_stack)
        QTest.keyClick(view, Qt.Key_Right)
        self.assertAlmostEqual(controller.current()["rect"][0], original[0] + 1)
        self.assertEqual(tab.page_index, 0)
        self.assertEqual(len(tab._undo_stack), count + 1)
        QTest.keyClick(view, Qt.Key_Down, Qt.ShiftModifier)
        self.assertAlmostEqual(controller.current()["rect"][1], original[1] + 10)
        field = controller.fields[0]
        field.setFocus()
        self.settle()
        QTest.keyClick(field, Qt.Key_Delete)
        self.assertIsNotNone(controller.current())
        view.setFocus()
        self.settle()
        QTest.keyPress(view, Qt.Key_Space)
        self.assertEqual(view.canvas.interaction_mode, "hand")
        QTest.keyRelease(view, Qt.Key_Space)
        self.assertEqual(view.canvas.interaction_mode, "select")
        self.assertIsNotNone(controller.current())
        QTest.keyClick(view, Qt.Key_Escape)
        self.assertIsNone(controller.current())

    def test_middle_pan_preserves_selected_object_and_undo_history(self):
        from PyQt5.QtCore import QEvent, QPoint, QPointF, Qt
        from PyQt5.QtGui import QMouseEvent
        tab = self.open_editor()
        controller = tab._object_controller
        controller.add("rectangle")
        self.settle()
        view = tab.view
        view.preview_zoom(4)
        rect = tuple(controller.current()["rect"])
        center = QPointF((rect[0]+rect[2])/2, (rect[1]+rect[3])/2)
        scene_center = view._page_transforms[0].map(center)
        view.centerOn(scene_center)
        start = view.mapFromScene(scene_center)
        selected, count = controller.selected, len(tab._undo_stack)
        before = view.horizontalScrollBar().value(), view.verticalScrollBar().value()
        self.assertGreater(before[0], 25)
        self.assertGreater(before[1], 15)
        for kind, pos, button, buttons in (
                (QEvent.MouseButtonPress, start, Qt.MiddleButton, Qt.MiddleButton),
                (QEvent.MouseMove, start + QPoint(25, 15), Qt.NoButton, Qt.MiddleButton),
                (QEvent.MouseButtonRelease, start + QPoint(25, 15), Qt.MiddleButton, Qt.NoButton)):
            event = QMouseEvent(kind, QPointF(pos), QPointF(view.viewport().mapToGlobal(pos)),
                                button, buttons, Qt.NoModifier)
            self.application.sendEvent(view.viewport(), event)
        self.assertEqual((view.horizontalScrollBar().value(), view.verticalScrollBar().value()),
                         (before[0]-25, before[1]-15))
        self.assertEqual(controller.selected, selected)
        self.assertEqual(tuple(controller.current()["rect"]), rect)
        self.assertIsNone(controller.drag)
        self.assertEqual(len(tab._undo_stack), count)
        self.assertEqual(view.canvas.interaction_mode, "select")

    def test_image_eight_handles_ratio_resize_and_undo(self):
        import fitz
        from PyQt5.QtCore import QPointF, QEvent, Qt
        from PyQt5.QtGui import QMouseEvent
        tab = self.open_editor()
        controller = tab._object_controller
        image = fitz.Pixmap(fitz.csRGB, fitz.IRect(0, 0, 20, 10), False)
        image.clear_with(200)
        controller.add("image", image.tobytes("png"), 2)
        self.settle()
        rect = fitz.Rect(controller.current()["rect"])
        self.assertTrue(controller.ratio_lock.isChecked())
        self.assertEqual(len(controller.outlines()), 9)
        for point, handle in controller._handles(rect):
            self.assertEqual(controller._handle_at(point, controller.current()), handle)
        view = tab.view
        def event(kind, x, y):
            point = view.mapFromScene(view._page_transforms[0].map(QPointF(x, y)))
            return QMouseEvent(kind, QPointF(point), Qt.LeftButton, Qt.LeftButton, Qt.NoModifier)
        count = len(tab._undo_stack)
        controller.mouse("mousePressEvent", event(QEvent.MouseButtonPress, rect.x1, rect.y1))
        controller.mouse("mouseMoveEvent", event(QEvent.MouseMove, rect.x1 + 20, rect.y1 + 5))
        self.assertAlmostEqual(controller.preview.width / controller.preview.height, 2)
        self.assertEqual(len(tab._undo_stack), count)
        controller.mouse("mouseReleaseEvent", event(QEvent.MouseButtonRelease, rect.x1 + 20, rect.y1 + 5))
        self.assertEqual(len(tab._undo_stack), count + 1)
        tab.undo()
        self.assertEqual(controller.current()["rect"], list(rect))

    def test_rotated_object_screen_axis_move_and_crop_handles(self):
        import fitz
        from PyQt5.QtCore import QPointF, QEvent, Qt
        from PyQt5.QtGui import QMouseEvent
        from PyQt5.QtTest import QTest
        tab = self.open_editor()
        controller = tab._object_controller
        for rotation in (0, 90, 180, 270):
            with self.subTest(rotation=rotation):
                page = tab.doc._doc[0]
                page.set_rotation(rotation)
                page.set_cropbox(fitz.Rect(10, 10, 270, 390))
                controller.add("rectangle")
                self.settle()
                rect = fitz.Rect(controller.current()["rect"])
                view = tab.view
                view.setFocus()
                self.settle()
                before = rect * tab.doc._doc[0].rotation_matrix
                QTest.keyClick(view, Qt.Key_Right)
                after = fitz.Rect(controller.current()["rect"]) * tab.doc._doc[0].rotation_matrix
                self.assertAlmostEqual(after.x0, before.x0 + 1, places=3)
                self.assertAlmostEqual(after.y0, before.y0, places=3)
                rect = fitz.Rect(controller.current()["rect"])
                center = fitz.Point((rect.x0 + rect.x1) / 2, (rect.y0 + rect.y1) / 2)
                display = center * tab.doc._doc[0].rotation_matrix
                def event(kind, dx=0, dy=0):
                    position = view.mapFromScene(view._page_transforms[0].map(QPointF(display.x + dx, display.y + dy)))
                    return QMouseEvent(kind, QPointF(position), Qt.LeftButton, Qt.LeftButton, Qt.ShiftModifier)
                controller.mouse("mousePressEvent", event(QEvent.MouseButtonPress))
                controller.mouse("mouseMoveEvent", event(QEvent.MouseMove, 20, 5))
                preview = controller.preview * tab.doc._doc[0].rotation_matrix
                original = rect * tab.doc._doc[0].rotation_matrix
                self.assertAlmostEqual(preview.y0, original.y0, places=3)
                self.assertGreater(preview.x0, original.x0)
                controller.cancel()
                for point, handle in controller._handles(rect):
                    self.assertEqual(controller._handle_at(point, controller.current()), handle)

    def test_resize_handles_keep_opposite_anchor_on_rotated_pages(self):
        import fitz
        from PyQt5.QtCore import QPointF, QEvent, Qt
        from PyQt5.QtGui import QMouseEvent
        tab = self.open_editor()
        controller = tab._object_controller
        for rotation in (0, 90, 180, 270):
            tab.doc._doc[0].set_rotation(rotation)
            controller.add("rectangle")
            self.settle()
            page = tab.doc._doc[0]
            rect = fitz.Rect(controller.current()["rect"])
            for center, handle in controller._handles(rect):
                with self.subTest(rotation=rotation, handle=handle):
                    def event(kind, point):
                        display = point * page.rotation_matrix
                        position = tab.view.mapFromScene(tab.view._page_transforms[0].map(
                            QPointF(display.x, display.y)))
                        return QMouseEvent(kind, QPointF(position), Qt.LeftButton,
                                           Qt.LeftButton, Qt.NoModifier)
                    x, y = handle
                    target = fitz.Point(center.x + (12 if x == 1 else -12 if x == 0 else 0),
                                        center.y + (8 if y == 1 else -8 if y == 0 else 0))
                    controller.mouse("mousePressEvent", event(QEvent.MouseButtonPress, center))
                    controller.mouse("mouseMoveEvent", event(QEvent.MouseMove, target))
                    preview = controller.preview
                    self.assertIsNotNone(preview)
                    # Resizing keeps the opposite edge or midpoint anchored.
                    self.assertAlmostEqual(preview.x0 + preview.width * (1 - x),
                                           rect.x0 + rect.width * (1 - x), places=4)
                    self.assertAlmostEqual(preview.y0 + preview.height * (1 - y),
                                           rect.y0 + rect.height * (1 - y), places=4)
                    self.assertAlmostEqual(preview.width, rect.width + (12 if x != .5 else 0), delta=2)
                    self.assertAlmostEqual(preview.height, rect.height + (8 if y != .5 else 0), delta=2)
                    controller.cancel()

    def test_numeric_image_ratio_and_unlocked_transform_setting(self):
        import fitz
        tab = self.open_editor()
        controller = tab._object_controller
        image = fitz.Pixmap(fitz.csRGB, fitz.IRect(0, 0, 20, 10), False)
        image.clear_with(200)
        controller.add("image", image.tobytes("png"), 2)
        self.settle()
        controller.fields[2].setValue(30)
        controller.apply()
        rect = fitz.Rect(controller.current()["rect"])
        self.assertAlmostEqual(rect.width / rect.height, 2)
        controller.fields[3].setValue(20)
        controller.apply()
        rect = fitz.Rect(controller.current()["rect"])
        self.assertAlmostEqual(rect.width / rect.height, 2)
        controller.ratio_lock.setChecked(False)
        controller.fields[3].setValue(10)
        controller.apply()
        rect = fitz.Rect(controller.current()["rect"])
        self.assertAlmostEqual(rect.height * 25.4 / 72, 10)
        self.assertFalse(controller.ratio_lock.isChecked())

    def test_native_image_ratio_setting_and_text_focus_are_independent(self):
        import fitz
        from PyQt5.QtCore import QPointF, QEvent, Qt
        from PyQt5.QtGui import QMouseEvent
        from PyQt5.QtTest import QTest
        tab = self.open_editor()
        controller = tab._object_controller
        image = fitz.Pixmap(fitz.csRGB, fitz.IRect(0, 0, 20, 10), False)
        image.clear_with(200)
        self.assertTrue(tab._perform_text_edit(lambda: tab.doc._doc[0].insert_image(
            fitz.Rect(40, 100, 200, 180), stream=image.tobytes("png"))))
        controller.activate()
        controller.selected = next(item["id"] for item in controller.items if item["kind"] == "image")
        controller.refresh()
        old_id = controller.selected
        controller.ratio_lock.setChecked(False)
        controller.fields[2].setValue(40)
        controller.apply()
        self.assertNotEqual(controller.selected, old_id)
        self.assertFalse(controller.ratio_lock.isChecked())
        tab.open_page_editor()
        tab.edit_span_at(QPointF(40, 55))
        self.settle()
        session = tab._inline_text
        self.assertIsNotNone(session)
        count = len(tab._undo_stack)
        for key in (Qt.Key_Right, Qt.Key_Delete, Qt.Key_Space):
            QTest.keyClick(session.input, key)
        self.assertEqual(len(tab._undo_stack), count)
        self.assertIsNotNone(controller.current())
        self.assertEqual(tab.view.canvas.interaction_mode, "select")
        session.cancel()
        # A text drag crossing an image stays with the canvas.
        controller.active = False
        controller.auto_selected = False
        view = tab.view
        position = view.mapFromScene(view._page_transforms[0].map(QPointF(100, 130)))
        event = QMouseEvent(QEvent.MouseMove, QPointF(position), Qt.NoButton, Qt.LeftButton, Qt.NoModifier)
        self.assertFalse(controller.mouse("mouseMoveEvent", event))

    def render_grid(self, grid):
        from PyQt5.QtTest import QTest

        grid.stop_rendering()
        grid._render_visible_thumbnails()
        for _ in range(400):
            if all(grid.pages.item(row).data(256) for row in grid.pages.visible_rows()):
                return
            QTest.qWait(20)
        self.fail("Visible organizer thumbnails did not complete")

    def test_editor_starts_in_detail_without_inline_mode_header(self):
        from pdfeditor.reader_view import TiledPageView
        tab = self.open_editor()
        self.assertFalse(tab.is_editor_overview())
        self.assertTrue(tab._edit_mode)
        self.assertIsNone(tab._page_grid)
        self.assertIsNone(tab._workspace_header)
        self.assertTrue(tab._zoom_input.isVisible())
        self.assertTrue(tab._page_size_label.isVisible())
        self.assertEqual(tab._page_size_label.text(), "98.8 × 141.1 mm")
        self.assertEqual(tab.statusBar().currentMessage(), "")
        self.assertIsInstance(tab.view, TiledPageView)
        self.assertEqual(tab.view.composition_backend, "cpu")
        self.assertTrue(tab.view.canvas._edit_boxes)

    def test_reader_button_uses_existing_save_checked_handoff(self):
        tab = self.open_editor()
        with patch.object(tab, "maybe_save", return_value=False) as save, \
                patch("pdfeditor.process_workspace.application_bridge") as bridge:
            tab._reader_mode_button.click()
        save.assert_called_once()
        bridge.assert_not_called()
        with patch.object(tab, "maybe_save", return_value=True), \
                patch("pdfeditor.process_workspace.application_bridge") as bridge:
            tab._reader_mode_button.click()
        bridge.return_value.launch.assert_called_once_with(
            self.window, tab, mode="reader", handoff_source=True)

    def test_object_commands_use_compact_icons(self):
        from PyQt5.QtCore import Qt
        tab = self.open_editor()
        controller = tab._object_controller
        for action in (controller.action, controller.rectangle_action,
                       controller.image_action):
            self.assertFalse(action.icon().isNull())
            button = tab._interaction_toolbar.widgetForAction(action)
            self.assertEqual(button.toolButtonStyle(), Qt.ToolButtonIconOnly)
            self.assertEqual(button.toolTip(), action.text())

    def test_editor_tiled_view_keeps_zoom_and_edit_interaction_bounded(self):
        from PyQt5.QtCore import QPointF
        from PyQt5.QtTest import QTest
        tab = self.open_editor()
        with patch.object(tab, "edit_span_at") as edit:
            tab.view.canvas.clicked.emit(QPointF(40, 60))
        edit.assert_called_once()
        tab.set_zoom(8.0)
        tab.view._plan_tiles()
        self.assertEqual(tab._cache, {})
        self.assertLessEqual(len(tab.view._wanted), 48)
        self.assertTrue(tab.view._pending or tab.view._wanted)
        for _ in range(400):
            if tab.page_index in tab.view._previews:
                break
            QTest.qWait(20)
        preview = tab.view._previews[tab.page_index]
        self.assertLessEqual(preview.width() * preview.height(), 1_100_000)

    def test_editor_text_element_can_be_resized(self):
        from PyQt5.QtCore import QPointF
        tab = self.open_editor()
        span = tab.doc.spans(tab.page_index)[0]
        x0, y0, x1, y1 = span["bbox"]

        tab.resize_span_at(QPointF((x0 + x1) / 2, (y0 + y1) / 2), 1.2)
        self.settle()

        resized = tab.doc.spans(tab.page_index)[0]
        self.assertGreater(resized["size"], span["size"])
        self.assertTrue(tab._dirty)

    def test_document_files_drop_anywhere_in_main_window(self):
        from PyQt5.QtCore import QMimeData, QPoint, QPointF, Qt, QUrl
        from PyQt5.QtGui import QDragEnterEvent, QDropEvent
        tab = self.open_editor()
        targets = (self.window._tabs.tabBar(), tab.view.viewport(),
                   tab._interaction_toolbar, tab.statusBar())
        for index, target in enumerate(targets):
            path = self.path.parent / ("dropped-%d.pdf" % index)
            path.write_bytes(self.original)
            mime = QMimeData()
            mime.setUrls([QUrl.fromLocalFile(str(path))])
            enter = QDragEnterEvent(
                QPoint(2, 2), Qt.CopyAction, mime, Qt.LeftButton, Qt.NoModifier)
            self.application.sendEvent(target, enter)
            self.assertTrue(enter.isAccepted())
            drop = QDropEvent(
                QPointF(2, 2), Qt.CopyAction, mime, Qt.LeftButton, Qt.NoModifier)
            self.application.sendEvent(target, drop)
            self.assertTrue(drop.isAccepted())
            self.settle()
            self.assertIsNotNone(self.window._find_open_tab(str(path)))

    def test_page_organizer_keeps_pdf_drop_as_page_insert(self):
        import fitz
        from PyQt5.QtCore import QMimeData, QPoint, QPointF, Qt, QUrl
        from PyQt5.QtGui import QDragEnterEvent, QDropEvent
        tab = self.open_editor()
        _dialog, grid = self.open_organizer(tab)
        inserted = self.path.parent / "inserted.pdf"
        with fitz.open() as document:
            document.new_page(width=200, height=300)
            document.save(inserted)
        mime = QMimeData()
        mime.setUrls([QUrl.fromLocalFile(str(inserted))])
        position = grid.pages.visualItemRect(grid.pages.item(0)).center()
        enter = QDragEnterEvent(
            QPoint(position), Qt.CopyAction, mime, Qt.LeftButton, Qt.NoModifier)
        self.assertTrue(self.window._page_organizer_owns_drop(grid.pages.viewport()))
        grid.pages.dragEnterEvent(enter)
        self.assertTrue(enter.isAccepted())
        drop = QDropEvent(
            QPointF(position), Qt.CopyAction, mime, Qt.LeftButton, Qt.NoModifier)
        grid.pages.dropEvent(drop)
        self.assertTrue(drop.isAccepted())
        self.assertEqual(tab.doc.page_count, 46)

    def test_separate_organizer_uses_wrapped_grid_without_full_page_raster(self):
        from pdfeditor.core import Document
        tab = self.open_editor()
        dialog, grid = self.open_organizer(tab)
        # Opening the dialog pumps editor paint events as well. Observe a fresh
        # thumbnail batch without including those unrelated full-page renders.
        for ratio in (1.0, 2.0):
            with self.subTest(device_pixel_ratio=ratio), \
                    patch.object(grid, "devicePixelRatioF", return_value=ratio):
                grid.refresh(tab.page_index)
                grid.pages.doItemsLayout()
                with patch.object(grid._raster_worker, "submit", wraps=grid._raster_worker.submit) as submit, \
                        patch.object(Document, "render", autospec=True) as render:
                    self.render_grid(grid)
                render.assert_not_called()
                self.assertTrue(submit.call_count)
                for call in submit.call_args_list:
                    document, _token, page, scale, _clip = call.args
                    self.assertIs(document, tab.doc)
                    width, height = document.page_size(page)
                    self.assertLess(scale / ratio, 1)
                    self.assertLessEqual(width * scale,
                                         grid.pages.iconSize().width() * ratio + 1)
                    self.assertLessEqual(height * scale,
                                         grid.pages.iconSize().height() * ratio + 1)
        self.assertTrue(dialog.isVisible())
        self.assertEqual(grid.pages.count(), 45)
        pages = grid.pages
        self.assertTrue(pages.dragEnabled())
        self.assertTrue(pages.acceptDrops())
        first, second = pages.visualItemRect(pages.item(0)), pages.visualItemRect(pages.item(1))
        self.assertEqual(first.top(), second.top())
        self.assertGreater(second.left(), first.right())

    def test_mouse_drag_starts_with_selected_page_payload(self):
        from PyQt5.QtCore import QEvent, QPoint, QPointF, Qt
        from PyQt5.QtGui import QMouseEvent
        from PyQt5.QtTest import QTest
        from pdfeditor.page_organizer import PAGE_MIME
        tab = self.open_editor()
        _dialog, grid = self.open_organizer(tab)
        pages = grid.pages
        point = pages.visualItemRect(pages.item(0)).center()
        with patch("pdfeditor.page_organizer.QDrag") as drag:
            QTest.mousePress(pages.viewport(), Qt.LeftButton, pos=point)
            for offset in (20, 60):
                move = QMouseEvent(QEvent.MouseMove, QPointF(point + QPoint(offset, 0)),
                                   Qt.NoButton, Qt.LeftButton, Qt.NoModifier)
                self.application.sendEvent(pages.viewport(), move)
            QTest.mouseRelease(pages.viewport(), Qt.LeftButton, pos=point + QPoint(60, 0))
        drag.assert_called_once_with(pages)
        mime = drag.return_value.setMimeData.call_args.args[0]
        self.assertEqual(json.loads(bytes(mime.data(PAGE_MIME))), [0])
        drag.return_value.exec_.assert_called_once_with(Qt.MoveAction)

    def test_drop_reorders_selected_pages_with_shared_undo_and_save(self):
        from PyQt5.QtCore import QByteArray, QMimeData, QPointF, Qt
        from PyQt5.QtGui import QDropEvent
        from pdfeditor.page_organizer import PAGE_MIME
        tab = self.open_editor()
        _dialog, grid = self.open_organizer(tab)
        pages = grid.pages
        target = pages.visualItemRect(pages.item(3)).topRight()
        mime = QMimeData()
        mime.setData(PAGE_MIME, QByteArray(json.dumps([0, 1]).encode("ascii")))
        event = QDropEvent(QPointF(target), Qt.MoveAction, mime, Qt.LeftButton, Qt.NoModifier)
        pages.dropEvent(event)
        self.assertTrue(event.isAccepted())
        self.assertTrue(tab._dirty)
        self.assertFalse(tab.is_editor_overview())
        self.assertIn("Page 03", tab.doc._doc[0].get_text())
        self.assertIn("Page 01", tab.doc._doc[2].get_text())
        self.assertEqual([pages.row(item) for item in pages.selectedItems()], [2, 3])
        self.assertEqual(self.path.read_bytes(), self.original)
        tab.undo()
        self.assertIn("Page 01", tab.doc._doc[0].get_text())
        tab.redo()
        self.assertIn("Page 03", tab.doc._doc[0].get_text())
        self.assertTrue(tab.save())
        import fitz
        with fitz.open(self.path) as saved:
            self.assertIn("Page 03", saved[0].get_text())

    def test_double_click_in_separate_organizer_returns_to_shared_editor(self):
        from PyQt5.QtCore import Qt
        from PyQt5.QtTest import QTest
        tab = self.open_editor()
        document = tab.doc
        dialog, grid = self.open_organizer(tab)
        pages = grid.pages
        point = pages.visualItemRect(pages.item(2)).center()
        QTest.mouseClick(pages.viewport(), Qt.LeftButton, pos=point)
        QTest.mouseDClick(pages.viewport(), Qt.LeftButton, pos=point)
        self.settle()
        self.assertFalse(tab.is_editor_overview())
        self.assertEqual(tab.page_index, 2)
        self.assertTrue(tab._edit_mode)
        self.assertFalse(dialog.isVisible())
        self.assertIs(tab.doc, document)
        self.assertTrue(tab._perform_text_edit(lambda: tab.doc.add_text_box(2, (35, 365), "Kept edit")))
        dialog, grid = self.open_organizer(tab)
        self.assertEqual(grid.pages.currentRow(), 2)
        grid.open_selected_page()
        self.assertIn("Kept edit", tab.doc._doc[2].get_text())
        tab.undo()
        self.assertNotIn("Kept edit", tab.doc._doc[2].get_text())

    def test_long_grid_renders_last_page_and_evicts_old_cards(self):
        tab = self.open_editor()
        dialog, grid = self.open_organizer(tab)
        with patch.object(grid, "_MAX_RENDERED_ROWS", 24):
            self.render_grid(grid)
            self.assertTrue(grid.pages.item(0).data(256))
            grid.pages.scrollToBottom()
            self.settle()
            self.render_grid(grid)
            self.assertIn(44, grid.pages.visible_rows())
            self.assertTrue(grid.pages.item(44).data(256))
            self.assertTrue(grid.pages.item(0).icon().isNull())
            self.assertLess(len(grid._rendered_rows), 30)
            dialog.hide()
            self.assertFalse(grid._thumbnail_timer.isActive())

    def test_page_organizer_action_opens_separate_dialog(self):
        tab = self.open_editor()
        with patch("pdfeditor.pages.PageOrganizerDialog") as dialog:
            tab.show_page_organizer()
        dialog.assert_called_once_with(tab, grid=True)
        dialog.return_value.exec_.assert_called_once()

    def test_editor_omits_view_modes_in_detail(self):
        from PyQt5.QtCore import Qt
        from PyQt5.QtTest import QTest
        tab = self.open_editor()
        for action in (tab._presentation_act, tab._full_screen_act):
            self.assertFalse(action.isVisible())
            self.assertFalse(action.isEnabled())
            self.assertTrue(action.shortcut().isEmpty())
            self.assertNotIn(action, tab._interaction_toolbar.actions())
            action.trigger()
        for key in (Qt.Key_F5, Qt.Key_F11):
            QTest.keyClick(tab, key)
        tab.toggle_presentation_mode()
        tab.toggle_full_screen()
        self.window.toggle_presentation()
        self.window.toggle_full_screen()
        self.settle()
        self.assertFalse(self.window.presentation_active)
        self.assertFalse(self.window.isFullScreen())
        self.assertFalse(tab.is_editor_overview())
        self.assertTrue(tab._interaction_toolbar.isVisible())

    def test_wheel_at_page_edge_does_not_leave_editor_page(self):
        tab = self.open_editor()
        tab.view._flip_accum = tab.view.FLIP_THRESHOLD
        with patch.object(tab, "next_page") as next_page, \
                patch.object(tab, "prev_page") as prev_page:
            tab.on_wheel_flip(1)
            tab.on_wheel_flip(-1)
        next_page.assert_not_called()
        prev_page.assert_not_called()
        self.assertEqual(tab.view._flip_accum, 0)

    def test_editor_label_follows_language_and_dirty_title(self):
        from pdfeditor import settings
        from pdfeditor.i18n import set_language
        tab = self.open_editor()
        try:
            with patch.object(settings, "tab_badge_mode", return_value="color_device"):
                tab._dirty = False
                tab._update_title()
                self.assertEqual(tab.tab_title(), "pages.pdf [RGB/CPU]")
                self.assertEqual(self.window._tabs.tabText(0), tab.tab_title())
                self.assertEqual(self.window.windowTitle(), "pages.pdf [RGB/CPU] — Leaflet")
                tab.mark_dirty()
                self.assertEqual(tab.tab_title(), "*pages.pdf [RGB/CPU]")
                self.assertEqual(self.window.windowTitle(), "*pages.pdf [RGB/CPU] — Leaflet")

            with patch.object(settings, "tab_badge_mode", return_value="mode_device"):
                for language, suffix in (("ko", "[편집/CPU]"), ("en", "[Edit/CPU]")):
                    set_language(language)
                    tab._dirty = False
                    tab._update_title()
                    self.assertEqual(tab.tab_title(), "pages.pdf " + suffix)
                    self.assertEqual(self.window._tabs.tabText(0), tab.tab_title())
                    self.assertEqual(self.window.windowTitle(), "pages.pdf " + suffix + " — Leaflet")
                    tab.mark_dirty()
                    self.assertEqual(tab.tab_title(), "*pages.pdf " + suffix)
                    self.assertEqual(self.window.windowTitle(), "*pages.pdf " + suffix + " — Leaflet")

            tab._dirty = False
            for mode, expected in (("color", "pages.pdf [RGB]"),
                                   ("device", "pages.pdf [CPU]"),
                                   ("none", "pages.pdf")):
                with patch.object(settings, "tab_badge_mode", return_value=mode):
                    tab._update_title()
                    self.assertEqual(tab.tab_title(), expected)
        finally:
            set_language("en")

    def test_window_title_tracks_actual_render_device(self):
        from types import SimpleNamespace

        tab = self.open_editor()
        tab.view._d2d_surface = Mock(
            info=SimpleNamespace(driver="hardware"))
        tab._update_title()
        self.assertEqual(self.window.windowTitle(), "pages.pdf [RGB/CPU] — Leaflet")
        tab.view._rasterized_pages = {0: "GPU"}
        tab.view._notify_render_device()
        self.assertEqual(self.window.windowTitle(), "pages.pdf [RGB/GPU] — Leaflet")
        tab.view._rasterized_pages = {0: "CPU+GPU"}
        tab.view._notify_render_device()
        self.assertEqual(self.window.windowTitle(), "pages.pdf [RGB/CPU+GPU] — Leaflet")
        with patch.object(tab.doc, "color_space", return_value="CMYK"):
            tab._update_title()
            self.assertEqual(self.window.windowTitle(), "pages.pdf [CMYK/CPU+GPU] — Leaflet")
            tab.view._rasterized_pages = {0: "GPU"}
            tab._update_title()
            self.assertEqual(self.window.windowTitle(), "pages.pdf [CMYK/GPU] — Leaflet")
        tab.view._d2d_surface.info.driver = "warp"
        tab._update_title()
        self.assertEqual(self.window.windowTitle(), "pages.pdf [RGB/CPU] — Leaflet")
        tab.view._d2d_surface = None

    def test_detect_pdf_color_space_variants_and_tab_badge_preference(self):
        import pymupdf
        from PyQt5.QtWidgets import QGroupBox
        from pdfeditor import settings
        from pdfeditor.core import detect_pdf_color_space
        from pdfeditor.preferences_dialog import PreferencesDialog

        rgb_doc = pymupdf.open()
        p = rgb_doc.new_page()
        p.draw_rect(pymupdf.Rect(10, 10, 40, 40), fill=(1, 0, 0))
        self.assertEqual(detect_pdf_color_space(rgb_doc), "RGB")
        rgb_doc.close()

        cmyk_stream_doc = pymupdf.open()
        p = cmyk_stream_doc.new_page()
        c_xref = cmyk_stream_doc.get_new_xref()
        cmyk_stream_doc.update_object(c_xref, "<<>>")
        cmyk_stream_doc.update_stream(c_xref, b"0 1 1 0 k 0 0 10 10 re f\n")
        cmyk_stream_doc.xref_set_key(p.xref, "Contents", f"{c_xref} 0 R")
        self.assertEqual(detect_pdf_color_space(cmyk_stream_doc), "CMYK")
        cmyk_stream_doc.close()

        icc4_doc = pymupdf.open()
        p = icc4_doc.new_page()
        icc_xref = icc4_doc.get_new_xref()
        icc4_doc.update_object(icc_xref, "<</N 4>>")
        cs_xref = icc4_doc.get_new_xref()
        icc4_doc.update_object(cs_xref, f"[/ICCBased {icc_xref} 0 R]")
        icc4_doc.xref_set_key(p.xref, "Resources", f"<</ColorSpace <</CS0 {cs_xref} 0 R>>>>")
        self.assertEqual(detect_pdf_color_space(icc4_doc), "CMYK")
        icc4_doc.close()

        icc3_doc = pymupdf.open()
        p = icc3_doc.new_page()
        icc_xref = icc3_doc.get_new_xref()
        icc3_doc.update_object(icc_xref, "<</N 3>>")
        cs_xref = icc3_doc.get_new_xref()
        icc3_doc.update_object(cs_xref, f"[/ICCBased {icc_xref} 0 R]")
        icc3_doc.xref_set_key(p.xref, "Resources", f"<</ColorSpace <</CS0 {cs_xref} 0 R>>>>")
        self.assertEqual(detect_pdf_color_space(icc3_doc), "RGB")
        icc3_doc.close()

        group_doc = pymupdf.open()
        p = group_doc.new_page()
        group_doc.xref_set_key(p.xref, "Group", "<</S /Transparency /CS /DeviceCMYK>>")
        self.assertEqual(detect_pdf_color_space(group_doc), "CMYK")
        group_doc.close()

        img_doc = pymupdf.open()
        p = img_doc.new_page()
        im_xref = img_doc.get_new_xref()
        img_doc.update_object(im_xref, "<</Type /XObject /Subtype /Image /Width 1 /Height 1 /BitsPerComponent 8 /ColorSpace /DeviceCMYK>>")
        img_doc.update_stream(im_xref, b"\x00\x00\x00\x00")
        img_doc.xref_set_key(p.xref, "Resources", f"<</XObject <</Im0 {im_xref} 0 R>>>>")
        self.assertEqual(detect_pdf_color_space(img_doc), "CMYK")
        img_doc.close()

        intent_doc = pymupdf.open()
        intent_doc.new_page()
        oi_xref = intent_doc.get_new_xref()
        intent_doc.update_object(oi_xref, "<</Type /OutputIntent /S /GTS_PDFX /OutputConditionIdentifier (FOGRA39 CMYK)>>")
        intent_doc.xref_set_key(intent_doc.pdf_catalog(), "OutputIntents", f"[{oi_xref} 0 R]")
        self.assertEqual(detect_pdf_color_space(intent_doc), "CMYK")
        intent_doc.close()

        tab = self.open_editor()
        tab._dirty = False
        tab._update_title()
        self.assertEqual(tab.tab_title(), "pages.pdf [RGB/CPU]")
        with patch.object(settings, "_load", return_value={"tab_badge_mode": "color_device"}), \
                patch.object(settings, "_save") as save:
            dialog = PreferencesDialog(self.window, lambda: None)
            titles = {box.title() for box in dialog.findChildren(QGroupBox)}
            dialog.close()
            self.assertIn("Tab status label", titles)
            self.window._select_tab_badge_mode("color")
            save.assert_called_once()
        with patch.object(settings, "tab_badge_mode", return_value="color"):
            self.window._sync_tab_title(tab)
            self.assertEqual(self.window._tabs.tabText(0), "pages.pdf [RGB]")

    def test_reorder_failure_restores_document_and_history(self):
        tab = self.open_editor()
        _dialog, grid = self.open_organizer(tab)
        def failure(_order):
            tab.doc._doc.delete_page(0)
            raise RuntimeError("test failed move")
        with patch.object(tab.doc, "reorder_pages", side_effect=failure), \
                patch("pdfeditor.document_tools.QMessageBox.warning"):
            self.assertFalse(grid.move_pages([0], 3))
        self.assertEqual(tab.doc.page_count, 45)
        self.assertIn("Page 01", tab.doc._doc[0].get_text())
        self.assertEqual(tab._undo_stack, [])
        self.assertFalse(tab._dirty)

    def test_reader_editor_entry_stays_in_menu_and_embedded_behavior(self):
        reader = self.module.new_window(str(self.path), workspace_mode="reader")
        self.settle()
        reading = reader._tabs.currentWidget()
        self.assertFalse(hasattr(reading, "_editor_mode_button"))
        self.assertEqual(reading._open_editor_act.shortcut().toString(), "Ctrl+E")
        self.assertIn(reading._open_editor_act, reading._interaction_toolbar.actions())
        self.assertIsNone(reading._workspace_header)
        with patch.object(reader, "open_editor") as launch:
            reading._open_editor_act.trigger()
        launch.assert_called_once_with(reading)
        embedded = self.module.new_window(str(self.path))
        self.settle()
        tab = embedded._tabs.currentWidget()
        self.assertIsNone(tab._page_grid)
        self.assertIsNone(tab._workspace_header)
        with patch("pdfeditor.pages.PageOrganizerDialog") as dialog:
            tab.show_page_organizer()
        dialog.assert_called_once_with(tab, grid=False)
        dialog.return_value.exec_.assert_called_once()


if __name__ == "__main__":
    unittest.main()
