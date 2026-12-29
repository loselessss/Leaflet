import gc
import importlib.util
import os
import sys
import unittest
import tempfile
from contextlib import contextmanager
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import Mock, patch


HAS_PYQT5 = importlib.util.find_spec("PyQt5") is not None


@unittest.skipUnless(HAS_PYQT5, "PyQt5가 설치된 환경에서 실행")
class LegacyEmbeddedModeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
        from PyQt5.QtWidgets import QApplication
        cls.app = QApplication.instance() or QApplication([])
        cls.app.setQuitOnLastWindowClosed(False)

    def setUp(self):
        # Other localization tests intentionally switch the process-wide
        # catalog. Embedded-mode assertions use the international default.
        from pdfeditor.i18n import set_language
        set_language("en")
        installer_language = patch("pdfeditor.settings._installer_ui_language", return_value="en")
        installer_language.start()
        self.addCleanup(installer_language.stop)

    @contextmanager
    def document_windows(self):
        import pymupdf as fitz
        from pdfeditor import legacy_app as app, settings

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "reader.pdf"
            with fitz.open() as pdf:
                page = pdf.new_page()
                page.insert_text((72, 72), "Read this sentence.")
                page.add_text_annot((100, 100), "Existing note")
                pdf.new_page()
                pdf.set_toc([[1, "Start", 1]])
                pdf.save(source)
            with patch.object(settings, "PATH", str(root / "settings.json")), \
                    patch("pdfeditor.paths.user_data_dir", return_value=str(root)), \
                    patch.object(settings, "_OLD_PATH", str(root / "absent")), \
                    patch.object(app, "_app_windows", []):
                try:
                    yield app, source
                finally:
                    windows = list(app._app_windows)
                    for window in windows:
                        for index in range(window._tabs.count()):
                            window._tabs.widget(index)._dirty = False
                        window.close()
                    for _ in range(4):
                        self.app.processEvents()
                    # Dispose test-owned windows while Qt is still alive.
                    # Leaving menu/event-filter cycles to Python GC can crash
                    # a later case in the same Windows Qt process.
                    from PyQt5.QtCore import QCoreApplication, QEvent
                    from PyQt5.QtTest import QTest
                    QTest.qWait(25)
                    for window in windows:
                        window.deleteLater()
                    QCoreApplication.sendPostedEvents(None, QEvent.DeferredDelete)
                    self.app.processEvents()
                    gc.collect()
                    if "pdfeditor.session_client" in sys.modules:
                        sys.modules["pdfeditor.session_client"].flush()
                    # Windows can keep the test database locked while the
                    # scene worker exits asynchronously after window close.
                    database = root / "cache" / "gpu-scenes.sqlite3"
                    for attempt in range(81):
                        try:
                            database.unlink(missing_ok=True)
                            break
                        except PermissionError as error:
                            if getattr(error, "winerror", None) != 32 or attempt == 80:
                                raise
                            QTest.qWait(25)

    def test_reader_closes_with_legacy_resident_preference(self):
        import json
        from PyQt5.QtWidgets import QAction
        from pdfeditor import settings

        with self.document_windows() as (module, source):
            Path(settings.PATH).write_text(json.dumps({"reader_resident": True}), encoding="utf-8")
            window = module.new_window(source, workspace_mode="reader")
            self.app.processEvents()
            menu_texts = [action.text() for action in window.findChildren(QAction)]
            self.assertNotIn("Keep reader in system tray", menu_texts)
            self.assertTrue(window.close())
            self.assertNotIn(window, module._app_windows)

    def test_source_windows_bypass_document_disk_cache_while_frozen_windows_keep_it(self):
        with self.document_windows() as (module, source):
            for frozen in (False, True):
                with self.subTest(frozen=frozen), patch.object(module, 'is_frozen', return_value=frozen):
                    window = module.new_window(force_new=True, workspace_mode='reader', standalone=True)
                    tab = window.open_in_tab(str(source))
                    self.settle()
                    self.assertEqual(tab.doc.disk_render_cache, frozen)
                    window.close()

    def test_leaflet_caption_button_returns_home_and_the_active_tab_reopens(self):
        with self.document_windows() as (module, source):
            window = module.new_window(workspace_mode='reader')
            tab = window.open_in_tab(str(source))
            self.settle()
            window._window_chrome.brand.click()
            self.assertIs(window._stack.currentWidget(), window._start_page)
            self.assertIs(window._tabs.currentWidget(), tab)
            self.assertFalse(window._start_page._back_btn.isHidden())
            window._tabs.tabBar().tabBarClicked.emit(window._tabs.currentIndex())
            self.assertIs(window._stack.currentWidget(), window._tabs)
            self.assertIs(window._tabs.currentWidget(), tab)

    def test_embedded_module_keeps_standalone_history_private(self):
        from pathlib import Path
        from PyQt5.QtCore import Qt
        from pdfeditor import settings

        with self.document_windows() as (module, source), \
                patch.object(settings, "_temporary_file_roots", return_value=()):
            favorite = str(Path(source).with_name("favorite.pdf"))
            settings.push_recent(favorite)
            settings.add_favorite(favorite)
            window = module.new_window(workspace_mode="reader")
            tab = window.open_in_tab(str(source))
            self.settle()
            self.assertIsNotNone(tab.doc)
            self.assertTrue(window._start_page.file_scroll.isHidden())
            self.assertFalse(tab._recent_menu.menuAction().isVisible())
            self.assertFalse(tab._fav_menu.menuAction().isVisible())
            self.assertEqual(tab.thumbs.verticalScrollBarPolicy(), Qt.ScrollBarAlwaysOff)
            self.assertEqual(tab.thumbs.horizontalScrollBarPolicy(), Qt.ScrollBarAlwaysOff)
            tab._toggle_favorite()
            tab.save_reading_position()
            self.assertEqual(settings.recent_files(), [favorite])
            self.assertEqual(settings.favorites(), [favorite])
            self.assertIsNone(settings.reading_position(source))
            standalone = module.new_window(workspace_mode="reader", standalone=True)
            self.assertIsNot(standalone, window)
            self.assertFalse(window.new_window().file_history_enabled)
            self.assertEqual(settings.recent_files(), [favorite])
            standalone.open_in_tab(str(source))
            self.settle()
            self.assertEqual(settings.recent_files(), [str(source), favorite])

    def test_first_open_renders_after_initial_layout_only_once(self):
        with self.document_windows() as (module, source):
            window = module.new_window(read_only=True)
            original = module.DocumentTab._render_current
            renders = []

            def record_render(tab):
                renders.append((tab.page_index, tab.view.zoom))
                return original(tab)

            with patch.object(module.DocumentTab, "_render_current", record_render):
                tab = window.open_in_tab(str(source))
                for _ in range(4):
                    self.app.processEvents()
            self.assertTrue(tab._view_ready)
            self.assertEqual(len(renders), 1, renders)
            self.assertEqual(renders[0][0], 0)

    def test_scan_search_offers_non_editing_ocr_from_reader(self):
        import pymupdf
        from PyQt5.QtWidgets import QMessageBox

        with self.document_windows() as (module, source):
            with pymupdf.open() as pdf:
                pdf.new_page()
                pdf.new_page()
                pdf.save(source)
            original = source.read_bytes()
            window = module.new_window(workspace_mode="reader")
            tab = window.open_in_tab(str(source))
            self.settle()
            tab.show_search()
            with patch("pdfeditor.textsel.QMessageBox.question", return_value=QMessageBox.Yes) as ask, \
                    patch.object(tab, "_ocr_available", return_value=True), \
                    patch.object(tab, "_launch_ocr") as launch, \
                    patch.object(tab, "_close_ocr_progress"):
                tab.search_start("needle")
                ask.assert_called_once()
                pages, on_page, on_finished = launch.call_args.args
                self.assertEqual(pages, [0, 1])
                on_page(1, [(10, 10, 40, 20, "Needle here"), (10, 30, 40, 40, "Other text")])
                on_finished()
            self.assertEqual(tab.thumbs._search_rows, [1])
            self.assertEqual(tab.page_index, 1)
            self.assertTrue(tab.read_only)
            self.assertEqual(source.read_bytes(), original)

    def test_find_sidebar_filters_thumbnails_and_marks_rotated_hit_locations(self):
        import pymupdf
        from PyQt5.QtCore import QPoint, Qt
        from PyQt5.QtTest import QTest
        from pdfeditor import settings

        with self.document_windows() as (module, source):
            with pymupdf.open() as pdf:
                first = pdf.new_page(width=400, height=600)
                first.insert_text((50, 80), "needle", fontsize=18)
                first.insert_text((150, 480), "needle", fontsize=18)
                first.set_cropbox(pymupdf.Rect(10, 20, 390, 580))
                first.set_rotation(90)
                pdf.new_page()
                pdf.new_page()
                pdf.new_page().insert_text((80, 100), "needle", fontsize=18)
                pdf.save(source)

            window = module.new_window(workspace_mode="reader")
            tab = window.open_in_tab(str(source))
            self.settle()
            tab.set_sidebar_mode("bookmarks")
            window.activateWindow()
            tab.view.setFocus()
            QTest.keyClick(tab.view, Qt.Key_F, Qt.ControlModifier)
            self.assertEqual(tab._sidebar_mode, "search")
            self.assertTrue(tab._search_edit.isVisible())
            self.assertTrue(tab._sidebar_container.isAncestorOf(tab._search_edit))
            self.assertEqual(settings.sidebar_mode(), "bookmarks")
            x_positions = [
                widget.mapTo(tab._sidebar_container, QPoint()).x()
                for widget in (tab._sidebar_search_title, tab._search_edit, tab._search_count)
            ]
            self.assertEqual(len(set(x_positions)), 1)
            sidebar_search = tab._sidebar_actions["search"]
            self.assertIn(sidebar_search, tab._sidebar_button.menu().actions())
            self.assertTrue(sidebar_search.isChecked())

            tab._search_edit.setText("needle")
            tab._search_edit.returnPressed.emit()
            self.assertEqual(tab.thumbs._search_rows, [0, 3])
            self.assertEqual(tab.thumbs.verticalScrollBarPolicy(), Qt.ScrollBarAlwaysOn)
            self.assertEqual(tab.thumbs.verticalScrollBar().marker_positions(10, 102), (10, 110))
            self.assertTrue(tab.thumbs.item(1).isHidden())
            self.assertTrue(tab.thumbs.item(2).isHidden())
            self.assertEqual(tab.thumbs.visible_rows(), [0, 3])
            marked = tab.thumbs._search_results[0][1]
            with pymupdf.open(source) as pdf:
                page = pdf[0]
                expected = page.search_for("needle")[1] * page.rotation_matrix
                self.assertAlmostEqual(marked.x(), expected.x0 / page.rect.width, places=5)
                self.assertAlmostEqual(marked.y(), expected.y0 / page.rect.height, places=5)

            for _ in range(200):
                if tab.thumbs.is_rendered(0):
                    break
                QTest.qWait(20)
            self.assertTrue(tab.thumbs.is_rendered(0))
            image = tab.thumbs._thumbnail_image_rect(0)
            hit = QPoint(round(image.x() + marked.center().x() * image.width()),
                         round(image.y() + marked.center().y() * image.height()))
            screenshot = tab.thumbs.viewport().grab().toImage()
            ratio = screenshot.devicePixelRatio()
            left = round((image.x() + marked.left() * image.width()) * ratio)
            top = round((image.y() + marked.top() * image.height()) * ratio)
            self.assertTrue(any(
                (color := screenshot.pixelColor(x, y)).red() > 170
                and color.green() < 90 and color.blue() < 110
                for x in range(left - 2, left + 4) for y in range(top - 2, top + 4)))
            QTest.mouseClick(tab.thumbs.viewport(), Qt.LeftButton, pos=hit)
            self.assertEqual(tab._search_pos, 1)
            tab.search_next()
            self.assertEqual(tab.page_index, 3)
            self.assertEqual(tab.thumbs.currentRow(), 3)

            tab._search_edit.setFocus()
            QTest.keyClick(tab._search_edit, Qt.Key_Escape)
            self.assertEqual(tab._sidebar_mode, "bookmarks")
            self.assertFalse(tab.thumbs.item(1).isHidden())
            self.assertEqual(tab._search_hits, [])
            sidebar_search.trigger()
            self.assertTrue(tab._search_edit.isVisible())
            self.assertTrue(sidebar_search.isChecked())

    def test_open_dialog_opens_multiple_files_and_reuses_pending_tabs(self):
        with self.document_windows() as (module, source):
            second = source.with_name("second.pdf")
            second.write_bytes(source.read_bytes())
            window = module.new_window(read_only=True)
            with patch.object(module.QFileDialog, "getOpenFileNames",
                              return_value=([str(source), str(second), str(source)], "")):
                window.open_dialog()
            self.assertEqual(window._tabs.count(), 2)
            for _ in range(4):
                self.app.processEvents()
            self.assertEqual([window._tabs.widget(i).doc.path for i in range(2)],
                             [str(source), str(second)])
            self.assertIs(window._tabs.currentWidget(), window._tabs.widget(0))

    def test_open_dialog_cancellation_does_not_create_a_tab(self):
        with self.document_windows() as (module, _source):
            window = module.new_window(read_only=True)
            with patch.object(module.QFileDialog, "getOpenFileNames", return_value=([], "")):
                window.open_dialog()
            self.assertEqual(window._tabs.count(), 0)

    def test_open_dialog_failure_does_not_block_other_selected_files(self):
        with self.document_windows() as (module, source):
            window = module.new_window(read_only=True)
            missing = str(source.with_name("missing.pdf"))
            with patch.object(module.QFileDialog, "getOpenFileNames",
                              return_value=([missing, str(source)], "")), \
                    patch.object(module.QMessageBox, "critical") as critical:
                window.open_dialog()
                for _ in range(4):
                    self.app.processEvents()
            critical.assert_called_once()
            self.assertEqual(window._tabs.count(), 1)
            self.assertEqual(window._tabs.widget(0).doc.path, str(source))

    def test_reopen_closed_tab_restores_page_and_zoom(self):
        with self.document_windows() as (module, source):
            window = module.new_window(read_only=True)
            tab = window.open_in_tab(str(source))
            for _ in range(4):
                self.app.processEvents()
            tab.show_page(1)
            tab.restore_view_state({"page": 1, "zoom": 1.5})
            state = tab.capture_view_state()
            window.close_tab(tab)
            self.assertEqual(window._tabs.count(), 0)
            self.assertTrue(window._reopen_tab_action.isEnabled())
            window.reopen_closed_tab()
            for _ in range(6):
                self.app.processEvents()
            restored = window._tabs.currentWidget()
            self.assertIsNot(restored, tab)
            self.assertEqual(restored.page_index, 1)
            self.assertAlmostEqual(restored.view.zoom, state["zoom"])
            self.assertFalse(window._closed_tabs)
            self.assertFalse(window._reopen_tab_action.isEnabled())

    def test_cancel_close_does_not_record_history(self):
        with self.document_windows() as (module, source):
            window = module.new_window(read_only=True)
            tab = window.open_in_tab(str(source))
            for _ in range(4):
                self.app.processEvents()
            with patch.object(tab, "maybe_save", return_value=False):
                window.close_tab(tab)
            self.assertEqual(window._tabs.count(), 1)
            self.assertFalse(window._closed_tabs)

    def test_dpi_refresh_preserves_view_state(self):
        with self.document_windows() as (module, source):
            window = module.new_window(read_only=True)
            tab = window.open_in_tab(str(source))
            for _ in range(4):
                self.app.processEvents()
            state = tab.capture_view_state()
            window._dpi_refresh.refresh()
            self.assertEqual(tab.page_index, state["page"])
            self.assertEqual(tab.view.zoom, state["zoom"])

    def test_reopen_failure_keeps_history_for_retry(self):
        with self.document_windows() as (module, source):
            window = module.new_window(read_only=True)
            tab = window.open_in_tab(str(source))
            for _ in range(4):
                self.app.processEvents()
            window.close_tab(tab)
            with patch.object(module.DocumentTab, "open_path"):
                window.reopen_closed_tab()
                for _ in range(4):
                    self.app.processEvents()
            self.assertEqual(window._tabs.count(), 0)
            self.assertEqual(len(window._closed_tabs), 1)
            self.assertTrue(window._reopen_tab_action.isEnabled())

    def test_closing_pending_reopen_keeps_shortcut_usable(self):
        with self.document_windows() as (module, source):
            window = module.new_window(read_only=True)
            tab = window.open_in_tab(str(source))
            for _ in range(4):
                self.app.processEvents()
            window.close_tab(tab)
            window.reopen_closed_tab()
            window.close_tab(window._tabs.currentWidget())
            self.assertFalse(window._reopening_tab)
            self.assertTrue(window._reopen_tab_action.isEnabled())
            self.assertEqual(len(window._closed_tabs), 1)

    def test_detach_preserves_document_and_embedded_policy(self):
        with self.document_windows() as (module, source):
            window = module.new_window(read_only=True, annotations_enabled=True,
                                       autosave_annotations=False)
            tab = window.open_in_tab(str(source))
            for _ in range(4):
                self.app.processEvents()
            document = tab.doc
            destination = window.detach_tab(tab)
            self.assertIs(destination._tabs.currentWidget(), tab)
            self.assertIs(tab.doc, document)
            self.assertIs(tab._shell, destination)
            self.assertEqual(destination.access_policy, window.access_policy)
            self.assertFalse(destination.updates_enabled)
            self.assertFalse(window._closed_tabs)

    def test_read_only_window_keeps_reading_and_blocks_all_edit_commands(self):
        from PyQt5.QtCore import Qt
        from PyQt5.QtWidgets import QAction, QAbstractItemView

        with self.document_windows() as (module, source):
            window = module.new_window(read_only=True)
            tab = window.open_in_tab(str(source))
            for _ in range(4):
                self.app.processEvents()
            self.assertTrue(window.read_only)
            self.assertTrue(tab.read_only)
            self.assertTrue(tab.doc.read_only)
            self.assertFalse(window.updates_enabled)
            self.assertIsNone(window._update_service)
            self.assertIsNone(window._recovery_store)
            for action in (tab._save_act, tab._edit_act, tab._pages_act,
                           tab._undo_act, tab._redo_act, tab._rotate_cw_act):
                self.assertFalse(action.isVisible())
                self.assertFalse(action.isEnabled())
                action.trigger()
            for owner in (window, tab):
                for name in dir(type(owner)):
                    method = getattr(owner, name)
                    if callable(method) and getattr(method, "requires_editing", False):
                        with self.subTest(command=name):
                            self.assertFalse(method())
            tab.set_edit_mode(True)
            self.assertFalse(tab._edit_mode)
            self.assertFalse(tab._dirty)
            self.assertEqual(tab._undo_stack, [])
            self.assertIsNone(tab._ocr_worker)
            with self.assertRaises(PermissionError):
                tab.doc.rotate_page(0, 90)

            tree = tab.bookmarks
            self.assertEqual(tree.dragDropMode(), QAbstractItemView.NoDragDrop)
            self.assertFalse(tree.topLevelItem(0).flags() & Qt.ItemIsEditable)
            self.assertTrue(tab._print_act.isEnabled())
            self.assertTrue(tab._search_act.isEnabled())
            shortcuts = {action.shortcut().toString(): action
                         for action in tab.findChildren(QAction)}
            for shortcut in ("Ctrl+C", "Ctrl+Shift+C", "Ctrl+A", "Ctrl+F", "Ctrl+P"):
                self.assertTrue(shortcuts[shortcut].isEnabled())
            tab.select_all()
            tab.copy_selection()
            self.assertIn("Read this sentence.", self.app.clipboard().text())
            tab.show_page(1)
            self.assertEqual(tab.page_index, 1)
            tab.set_zoom(1.25)
            self.assertEqual(tab.view.zoom, 1.25)
            note = tab.doc.annots(0)[0]
            with patch("pdfeditor.annots.QMessageBox.exec_"), patch(
                    "pdfeditor.annots.QInputDialog.getMultiLineText") as edit:
                tab.edit_annot(note)
                edit.assert_not_called()
            self.assertFalse(tab._dirty)

    def test_new_windows_inherit_policy_and_cannot_reuse_opposite_mode(self):
        with self.document_windows() as (module, source):
            editor = module.new_window()
            reader = module.new_window(read_only=True)
            self.assertIsNot(editor, reader)
            self.assertIs(module.new_window(read_only=False), editor)
            self.assertIs(module.new_window(read_only=True), reader)
            child = reader.new_window()
            self.assertIsNot(child, reader)
            self.assertTrue(child.read_only)
            self.assertFalse(child.updates_enabled)
            tab = editor.open_in_tab(str(source))
            for _ in range(4):
                self.app.processEvents()
            self.assertFalse(reader._adopt_tab(editor, tab, 0))
            self.assertEqual(editor._tabs.indexOf(tab), 0)
            self.assertEqual(reader._tabs.count(), 0)
            self.assertFalse(reader.open_snapshot_in_tab("missing.pdf", str(source)))

    def test_read_only_does_not_enable_self_updates_or_recovery(self):
        from pdfeditor.legacy_app import AppWindow
        with patch("pdfeditor.legacy_app.GitHubUpdateService") as updater:
            window = AppWindow(read_only=True)
            try:
                updater.assert_not_called()
                self.assertIsNone(window._recovery_store)
            finally:
                window.close()

    def test_annotation_mode_autosaves_and_restores_without_changing_pdf(self):
        from PyQt5.QtCore import QPointF
        from PyQt5.QtTest import QTest
        from PyQt5.QtWidgets import QAction
        from pdfeditor.core import Document

        with self.document_windows() as (module, source):
            original = source.read_bytes()
            window = module.new_window(read_only=True, annotations_enabled=True)
            tab = window.open_in_tab(str(source))
            for _ in range(4):
                self.app.processEvents()
            self.assertTrue(tab.annotations_enabled)
            self.assertTrue(tab._save_act.isEnabled())
            self.assertFalse(tab._edit_act.isVisible())
            self.assertFalse(tab._pages_act.isVisible())
            menu = [action.text() for action in tab.findChildren(QAction)]
            self.assertIn("Save PDF with annotations...", menu)
            tab._annotation_timer.setInterval(20)
            with patch("pdfeditor.annots.QInputDialog.getMultiLineText",
                       return_value=("New annotation", True)):
                tab._add_note_at(QPointF(80, 80))
            self.assertTrue(tab._dirty)
            self.assertTrue(tab._annotation_timer.isActive())
            self.assertTrue(tab._undo_act.isEnabled())
            QTest.qWait(60)
            self.assertFalse(tab._dirty)
            self.assertEqual(source.read_bytes(), original)
            tab.undo()
            self.assertEqual(len(tab.doc.annots(0)), 1)
            QTest.qWait(60)
            tab.redo()
            self.assertEqual(len(tab.doc.annots(0)), 2)
            # Closing immediately must flush the pending timer's changes.
            self.assertTrue(tab.maybe_save())
            self.assertFalse(tab._dirty)
            readback = Document(str(source), read_only=True, annotations_enabled=False)
            try:
                self.assertEqual(readback.annots(0)[-1]["text"], "New annotation")
            finally:
                readback.close()
            child = window.new_window()
            self.assertEqual(child.access_policy, window.access_policy)
            reader = module.new_window(read_only=True, annotations_enabled=False)
            manual = module.new_window(read_only=True, annotations_enabled=True,
                                       autosave_annotations=False)
            self.assertIsNot(reader, window)
            self.assertIsNot(manual, window)
            self.assertFalse(manual._adopt_tab(window, tab, 0))

    def test_annotation_autosave_off_requires_save_and_can_cancel_close(self):
        from PyQt5.QtCore import QPointF
        from PyQt5.QtWidgets import QMessageBox
        with self.document_windows() as (module, source):
            window = module.new_window(read_only=True, annotations_enabled=True,
                                       autosave_annotations=False)
            tab = window.open_in_tab(str(source))
            for _ in range(4):
                self.app.processEvents()
            with patch("pdfeditor.annots.QInputDialog.getMultiLineText",
                       return_value=("Manual annotation", True)):
                tab._add_note_at(QPointF(80, 80))
            self.assertFalse(tab._annotation_timer.isActive())
            sidecar = Path(str(source) + ".spdf-annotations.json")
            self.assertFalse(sidecar.exists())
            with patch("pdfeditor.annots.QMessageBox.exec_", return_value=QMessageBox.Cancel):
                self.assertFalse(tab.maybe_save())
            self.assertTrue(tab._dirty)
            self.assertTrue(tab.save())
            self.assertTrue(sidecar.exists())
            self.assertFalse(tab._dirty)

    def test_annotation_save_failure_keeps_pending_edits_and_cancelable_close(self):
        from PyQt5.QtCore import QPointF
        from PyQt5.QtWidgets import QMessageBox
        with self.document_windows() as (module, source):
            window = module.new_window(read_only=True, annotations_enabled=True)
            tab = window.open_in_tab(str(source))
            for _ in range(4):
                self.app.processEvents()
            with patch("pdfeditor.annots.QInputDialog.getMultiLineText",
                       return_value=("Do not lose this", True)):
                tab._add_note_at(QPointF(80, 80))
            with patch.object(tab.doc, "save_annotations", side_effect=OSError("disk full")):
                tab._autosave_annotations()
                self.assertTrue(tab._dirty)
                self.assertIn("could not be saved", tab.statusBar().currentMessage())
                with patch("pdfeditor.annots.QMessageBox.exec_", return_value=QMessageBox.Cancel):
                    self.assertFalse(tab.maybe_save())
                target = source.with_name("exported.pdf")
                with patch("pdfeditor.annotation_ui.QFileDialog.getSaveFileName",
                           return_value=(str(target), "PDF")):
                    self.assertTrue(tab.save_as_dialog())
                self.assertTrue(target.exists())
                self.assertEqual(tab.doc.path, str(source))
                self.assertTrue(tab._dirty)
            self.assertTrue(tab.save())

    def test_annotation_mode_can_edit_existing_note_and_delete_with_undo(self):
        with self.document_windows() as (module, source):
            window = module.new_window(read_only=True, annotations_enabled=True,
                                       autosave_annotations=False)
            tab = window.open_in_tab(str(source))
            for _ in range(4):
                self.app.processEvents()
            note = tab.doc.annots(0)[0]
            with patch("pdfeditor.annots.QInputDialog.getMultiLineText",
                       return_value=("Revised original note", True)):
                tab.edit_annot(note)
            self.assertEqual(tab.doc.annots(0)[0]["text"], "Revised original note")
            tab.delete_annot(tab.doc.annots(0)[0])
            self.assertEqual(tab.doc.annots(0), [])
            tab.undo()
            self.assertEqual(tab.doc.annots(0)[0]["text"], "Revised original note")
            tab.undo()
            self.assertEqual(tab.doc.annots(0)[0]["text"], "Existing note")

    def test_host_default_never_reuses_or_inherits_standalone_updater(self):
        with self.document_windows() as (module, source):
            with patch("pdfeditor.legacy_app.GitHubUpdateService"), patch(
                    "pdfeditor.legacy_app.settings.automatic_update_check_due", return_value=False):
                standalone = module.new_window(updates_enabled=True)
                embedded = module.new_window()
                self.assertIsNot(embedded, standalone)
                self.assertFalse(embedded.updates_enabled)
                self.assertIsNone(embedded._update_service)

    def settle(self):
        from PyQt5.QtTest import QTest
        QTest.qWait(40)
        for _ in range(6):
            self.app.processEvents()

    def test_reader_dispatches_editor_process_with_source_and_update_policy(self):
        from pdfeditor.reader_view import ReaderPageView
        with self.document_windows() as (module, source):
            reader = module.new_window(workspace_mode="reader")
            tab = reader.open_in_tab(str(source))
            self.settle()
            with patch("pdfeditor.process_workspace.application_bridge") as bridge:
                child = reader.open_editor(tab)
                self.assertIs(child, bridge.return_value.launch.return_value)
                bridge.return_value.launch.assert_called_once_with(
                    reader, tab, recovery=False, handoff_source=True)
            self.assertIsInstance(tab.view, ReaderPageView)
            self.assertFalse(reader.updates_enabled)
            self.assertTrue(tab._open_editor_act.isVisible())
            self.assertFalse(tab._edit_act.isVisible())
            child = reader.new_window()
            self.assertEqual(child.workspace_mode, "reader")
            self.assertFalse(child.updates_enabled)

    def test_standalone_reader_annotations_save_to_pdf_with_visible_save_actions(self):
        from PyQt5.QtCore import QPointF
        from PyQt5.QtWidgets import QAction
        with self.document_windows() as (module, source):
            original = source.read_bytes()
            reader = module.new_window(str(source), workspace_mode="reader")
            self.settle()
            tab = reader._tabs.currentWidget()
            self.assertTrue(tab.read_only)
            self.assertTrue(tab.annotations_enabled)
            self.assertFalse(reader.autosave_annotations)
            self.assertIs(module.new_window(workspace_mode="reader"), reader)
            actions = {action.shortcut().toString(): action
                       for action in tab.findChildren(QAction) if action.shortcut().toString()}
            for shortcut in ("Ctrl+S", "Ctrl+Shift+S", "Ctrl+H", "Ctrl+M"):
                self.assertTrue(actions[shortcut].isVisible(), shortcut)
                self.assertTrue(actions[shortcut].isEnabled(), shortcut)
            self.assertEqual(actions["Ctrl+S"].text(), "Save")
            self.assertEqual(actions["Ctrl+Shift+S"].text(), "Save As...")
            with patch("pdfeditor.annots.QInputDialog.getMultiLineText",
                       return_value=("Reader note", True)):
                tab._add_note_at(QPointF(80, 100))
            self.assertTrue(tab._dirty)
            self.assertFalse(tab._annotation_timer.isActive())
            self.assertEqual(source.read_bytes(), original)
            with patch("pdfeditor.process_workspace.application_bridge"):
                actions["Ctrl+S"].trigger()
            self.assertFalse(tab._dirty)
            self.assertFalse(tab.doc.annotations_dirty)
            from pdfeditor.core import Document
            reopened = Document(str(source))
            try:
                self.assertEqual(reopened.annots(0)[-1]["text"], "Reader note")
            finally:
                reopened.close()
            tab.undo()
            self.assertTrue(tab._dirty)
            self.assertEqual(len(tab.doc.annots(0)), 1)
            tab.redo()
            self.assertEqual(tab.doc.annots(0)[-1]["text"], "Reader note")

    def test_reader_save_as_changes_current_path_and_prompts_before_editor_handoff(self):
        with self.document_windows() as (module, source):
            reader = module.new_window(str(source), workspace_mode="reader")
            self.settle()
            tab = reader._tabs.currentWidget()
            original = source.read_bytes()
            tab.doc.add_note(0, 80, 100, "Copied note")
            tab._annotation_changed()
            target = source.with_name("copy.pdf")
            with patch("pdfeditor.annots.QFileDialog.getSaveFileName",
                       return_value=(str(target), "PDF (*.pdf)")), \
                    patch("pdfeditor.annots.choose_save_options", return_value=(False, False, None, None)), \
                    patch("pdfeditor.process_workspace.application_bridge"):
                self.assertTrue(tab.save_as_dialog())
            self.assertEqual(tab.doc.path, str(target))
            self.assertEqual(source.read_bytes(), original)
            self.assertFalse(tab._dirty)
            with patch.object(tab, "maybe_save", return_value=False) as prompt, \
                    patch("pdfeditor.process_workspace.application_bridge") as bridge:
                self.assertIsNone(reader.open_editor(tab))
            prompt.assert_called_once_with()
            bridge.assert_not_called()

    def test_reader_save_failure_and_new_changes_during_handoff_remain_open(self):
        from PyQt5.QtWidgets import QMessageBox
        with self.document_windows() as (module, source):
            reader = module.new_window(str(source), workspace_mode="reader")
            self.settle()
            tab = reader._tabs.currentWidget()
            tab.doc.add_note(0, 80, 100, "Pending note")
            tab._annotation_changed()
            with patch.object(tab.doc, "save_reader_pdf", side_effect=OSError("locked")), \
                    patch("pdfeditor.annots.QMessageBox.critical"):
                self.assertFalse(tab.save())
            self.assertTrue(tab._dirty)
            with patch("pdfeditor.annots.QMessageBox.exec_", return_value=QMessageBox.Cancel):
                self.assertFalse(tab.maybe_save())
            reader._complete_workspace_handoff(tab)
            self.assertGreaterEqual(reader._tabs.indexOf(tab), 0)
            self.assertTrue(tab.doc.annotations_dirty)

    def test_reader_refresh_preserves_pending_annotations_and_reenables_them_after_reload(self):
        from pdfeditor.document_snapshot import DocumentSnapshot, file_revision
        from pdfeditor.process_workspace import WorkspaceBridge
        with self.document_windows() as (module, source):
            reader = module.new_window(str(source), workspace_mode="reader")
            self.settle()
            tab = reader._tabs.currentWidget()
            original = tab.doc
            bridge = WorkspaceBridge(self.app)
            try:
                snapshot = DocumentSnapshot(str(source))
                bridge.refreshing[tab] = ("pending", original, 0)
                tab.doc.add_note(0, 80, 100, "Pending note")
                tab._annotation_changed()
                bridge.finish_refresh(tab, "pending", snapshot, None)
                self.assertIs(tab.doc, original)
                self.assertTrue(tab._dirty)
                self.assertEqual(tab.doc.annots(0)[-1]["text"], "Pending note")
                with patch.object(bridge, "report"):
                    bridge.refresh_readers(str(source), [0, 0, 0, 0])
                self.assertFalse(bridge.refreshing)
                # Simulate discarding local changes before accepting a reload.
                tab._dirty = False
                snapshot = DocumentSnapshot(str(source))
                bridge.refreshing[tab] = ("clean", original, 0)
                bridge.finish_refresh(tab, "clean", snapshot, None)
                self.settle()
                self.assertIsNot(tab.doc, original)
                self.assertTrue(tab.doc.annotations_in_pdf)
                self.assertTrue(tab.annotations_enabled)
                tab.doc.add_note(0, 90, 110, "After refresh")
                tab._annotation_changed()
                with patch("pdfeditor.process_workspace.application_bridge"):
                    self.assertTrue(tab.save())
                self.assertEqual(tab.doc._source_revision, file_revision(str(source)))
            finally:
                bridge.timer.stop()
                bridge.server.close()
                bridge.deleteLater()

    def test_reader_can_discard_annotations_during_editor_handoff(self):
        from PyQt5.QtWidgets import QMessageBox
        with self.document_windows() as (module, source):
            reader = module.new_window(str(source), workspace_mode="reader")
            self.settle()
            tab = reader._tabs.currentWidget()
            original = source.read_bytes()
            tab.doc.add_note(0, 80, 100, "Discarded note")
            tab._annotation_changed()
            with patch("pdfeditor.annots.QMessageBox.exec_", return_value=QMessageBox.Discard), \
                    patch("pdfeditor.process_workspace.application_bridge"):
                reader.open_editor(tab)
            reader._complete_workspace_handoff(tab)
            self.assertEqual(reader._tabs.count(), 0)
            self.assertEqual(source.read_bytes(), original)

    def test_editor_hands_saved_document_to_reader_and_cancel_keeps_tab(self):
        with self.document_windows() as (module, source):
            editor = module.new_window(str(source), workspace_mode="editor")
            self.settle()
            tab = editor._tabs.currentWidget()
            with patch("pdfeditor.process_workspace.application_bridge") as bridge, \
                    patch.object(tab, "maybe_save", return_value=True) as maybe_save:
                child = editor.open_reader()
            self.assertIs(child, bridge.return_value.launch.return_value)
            maybe_save.assert_called_once_with()
            bridge.return_value.launch.assert_called_once_with(
                editor, tab, mode="reader", handoff_source=True)

            with patch("pdfeditor.process_workspace.application_bridge") as bridge, \
                    patch.object(tab, "maybe_save", return_value=False):
                self.assertIsNone(editor.open_reader())
            bridge.assert_not_called()
            self.assertGreaterEqual(editor._tabs.indexOf(tab), 0)

    def test_successful_handoff_closes_only_the_source_tab(self):
        with self.document_windows() as (module, source):
            second_path = source.with_name("second.pdf")
            second_path.write_bytes(source.read_bytes())
            reader = module.new_window(str(source), workspace_mode="reader")
            self.settle()
            first = reader._find_open_tab(str(source))
            second = reader.open_in_tab(str(second_path))
            self.settle()
            reader._complete_workspace_handoff(first)
            self.settle()
            self.assertEqual(reader._tabs.count(), 1)
            self.assertIs(reader._tabs.widget(0), second)
            self.assertIn(reader, module._app_windows)
            self.assertTrue(reader.isVisible())

    def test_embedded_reader_has_no_editor_escape_hatch(self):
        from pdfeditor.widgets import PageView
        with self.document_windows() as (module, source):
            embedded = module.new_window(read_only=True)
            tab = embedded.open_in_tab(str(source))
            self.settle()
            self.assertIsInstance(tab.view, PageView)
            self.assertIsNone(embedded.open_editor(tab))
            self.assertIsNone(tab._open_editor_act)
            standalone = module.new_window(workspace_mode="reader")
            self.assertIsNot(standalone, embedded)
            self.assertFalse(standalone._adopt_tab(embedded, tab, 0))
            with self.assertRaises(ValueError):
                module.new_window(read_only=True, workspace_mode="editor")

    def test_only_editor_automatically_checks_recovery(self):
        from PyQt5.QtTest import QTest
        store = Mock()
        with (
            self.document_windows() as (module, _source),
            patch.object(self.app, "_spdf_recovery_store", store, create=True),
            patch.object(self.app, "_spdf_recovery_prompted", False, create=True),
            patch("pdfeditor.recovery_ui.show_recovery_dialog") as prompt,
        ):
            reader = module.new_window(workspace_mode="reader")
            QTest.qWait(475)
            self.assertFalse(self.app._spdf_recovery_prompted)
            with patch.object(reader, "open_editor") as open_editor:
                reader.show_recovery(automatic=True)
                open_editor.assert_not_called()
                reader.show_recovery()
                open_editor.assert_called_once_with(recovery=True)
            store.available.assert_not_called()
            prompt.assert_not_called()

            editor = module.new_window(workspace_mode="editor")
            QTest.qWait(475)
            prompt.assert_called_once_with(editor, automatic=True)

    def test_recovery_prompt_is_not_reentered_by_startup_timer(self):
        with self.document_windows() as (module, source):
            editor = module.new_window(workspace_mode="editor")
            editor._recovery_store = Mock()
            with patch("pdfeditor.recovery_ui.show_recovery_dialog",
                       side_effect=lambda *args, **kwargs: editor.show_recovery(automatic=True)) as prompt:
                editor.show_recovery()
                editor.show_recovery(automatic=True)
            prompt.assert_called_once_with(editor, automatic=False)

    def test_repeated_workspace_close_and_collection_keeps_save_usable(self):
        import gc
        with self.document_windows() as (module, source):
            for _ in range(6):
                window = module.new_window(str(source), workspace_mode="editor")
                self.settle()
                self.assertTrue(window._tabs.currentWidget().save())
                window.close()
                self.settle()
                gc.collect()
                reader = module.new_window(str(source), workspace_mode="reader")
                self.settle()
                self.assertTrue(reader._tabs.currentWidget().doc.render(0, .2)[3])
                reader.close()
                self.settle()
                gc.collect()

    def test_reader_and_embedded_windows_keep_view_modes(self):
        from pdfeditor.i18n import set_language
        set_language("en")
        with self.document_windows() as (module, source):
            for options in ({"workspace_mode": "reader"}, {}, {"read_only": True}):
                with self.subTest(options=options):
                    window = module.new_window(str(source), **options)
                    self.settle()
                    tab = window._tabs.currentWidget()
                    self.assertNotIn("[Edit-only]", tab.tab_title())
                    for action, shortcut in ((tab._presentation_act, "F5"),
                                             (tab._full_screen_act, "F11")):
                        self.assertTrue(action.isVisible())
                        self.assertTrue(action.isEnabled())
                        self.assertEqual(action.shortcut().toString(), shortcut)
                        self.assertIn(action, tab._interaction_toolbar.actions())
                    window.toggle_full_screen()
                    self.assertTrue(window.isFullScreen())
                    window.toggle_full_screen()
                    window.toggle_presentation()
                    self.assertTrue(window.presentation_active)
                    window.toggle_presentation()
                    self.assertFalse(window.presentation_active)

    def test_theme_ribbon_is_visible_only_in_standalone_workspaces(self):
        with self.document_windows() as (module, source):
            for mode in ('reader', 'editor', None):
                with self.subTest(mode=mode):
                    window = module.new_window(str(source), workspace_mode=mode)
                    self.settle()
                    tab = window._tabs.currentWidget()
                    if mode is None:
                        self.assertFalse(hasattr(tab, '_theme_button'))
                    else:
                        button = tab._theme_button
                        self.assertIn(button, tab._interaction_toolbar.findChildren(type(button)))
                        self.assertFalse(button.isHidden())
                        self.assertTrue(button.text())
                        self.assertFalse(button.icon().isNull())
                        from PyQt5.QtCore import Qt
                        self.assertEqual(button.toolButtonStyle(), Qt.ToolButtonIconOnly)
                        bar = tab._interaction_toolbar
                        self.assertEqual(bar.contextMenuPolicy(), Qt.PreventContextMenu)
                        self.assertFalse(bar.toggleViewAction().isVisible())
                        restore = tab._command_bar_act
                        self.assertTrue(restore.isChecked())
                        restore.trigger()
                        self.assertTrue(bar.isHidden())
                        self.assertFalse(restore.isChecked())
                        restore.trigger()
                        self.assertFalse(bar.isHidden())
                        self.assertTrue(restore.isChecked())
                        bar.hide()
                        self.assertFalse(restore.isChecked())
                        restore.trigger()
                        self.assertFalse(bar.isHidden())
                        if mode == 'reader':
                            self.assertIn(tab._open_editor_act, tab._interaction_toolbar.actions())
                            self.assertNotIn(tab._back_view_act, tab._interaction_toolbar.actions())
                            self.assertNotIn(tab._forward_view_act, tab._interaction_toolbar.actions())

    def test_reader_selection_does_not_probe_for_ocr(self):
        with self.document_windows() as (module, source):
            reader = module.new_window(workspace_mode="reader")
            tab = reader.open_in_tab(str(source))
            self.settle()
            with patch.object(tab.doc, "has_text", side_effect=AssertionError("unexpected OCR probe")):
                tab._clear_selection()
                tab._show_selection()
                self.assertFalse(tab.selection_payload().requires_ocr)

    def test_reader_rotation_actions_are_view_only_and_thumbnails_follow(self):
        from PyQt5.QtCore import Qt
        from PyQt5.QtTest import QTest
        import time
        with self.document_windows() as (module, source):
            original = source.read_bytes()
            reader = module.new_window(workspace_mode="reader")
            tab = reader.open_in_tab(str(source))
            self.settle()
            for action in (tab._rotate_cw_act, tab._rotate_ccw_act):
                self.assertTrue(action.isVisible())
                self.assertTrue(action.isEnabled())
                self.assertIn(action, tab._interaction_toolbar.actions())
            self.assertEqual(tab._rotate_cw_act.shortcut().toString(), "Ctrl+]")
            self.assertEqual(tab._rotate_ccw_act.shortcut().toString(), "Ctrl+[")
            tab._rotate_cw_act.trigger()
            self.settle()
            tab._render_visible_thumbs()
            self.assertEqual(tab.view.page_rotation(0), 90)
            deadline = time.monotonic() + 10
            while (tab.thumbs.item(0).data(Qt.UserRole + 1) <= 1
                   and time.monotonic() < deadline):
                QTest.qWait(30)
            self.assertGreater(tab.thumbs.item(0).data(Qt.UserRole + 1), 1)
            self.assertEqual(tab.doc._doc[0].rotation, 0)
            self.assertFalse(tab.doc._doc.is_dirty)
            self.assertFalse(tab._dirty)
            self.assertEqual(tab._undo_stack, [])
            self.assertTrue(tab._save_act.isEnabled())
            self.assertEqual(source.read_bytes(), original)
            tab._rotate_ccw_act.trigger()
            self.assertEqual(tab.view.page_rotation(0), 0)
            editor = module.new_window(str(source), workspace_mode="editor")
            self.settle()
            editing = editor._tabs.currentWidget()
            editing._rotate_cw_act.trigger()
            self.assertEqual(editing.doc._doc[0].rotation, 90)
            self.assertTrue(editing._dirty)
            editing.undo()
            self.assertEqual(editing.doc._doc[0].rotation, 0)

    def test_switching_and_closing_tabs_keeps_menu_bars_alive(self):
        from PyQt5 import sip
        from PyQt5.QtTest import QTest
        with self.document_windows() as (module, source):
            reader = module.new_window(workspace_mode="reader")
            first = reader.open_in_tab(str(source))
            other = source.with_name("second.pdf")
            other.write_bytes(source.read_bytes())
            second = reader.open_in_tab(str(other))
            self.settle()
            for tab in (first, second, first):
                reader._tabs.setCurrentWidget(tab)
                QTest.qWait(20)
                self.assertFalse(sip.isdeleted(tab._menubar))
                self.assertIs(reader.menuBar(), tab._menubar)
            reader.close_tab(first)
            QTest.qWait(30)
            self.assertFalse(sip.isdeleted(second._menubar))
            self.assertIs(reader.menuBar(), second._menubar)

    def test_editor_saves_and_refreshes_reader_without_moving_view(self):
        from PyQt5.QtWidgets import QMessageBox
        with self.document_windows() as (module, source):
            reader = module.new_window(workspace_mode="reader")
            tab = reader.open_in_tab(str(source))
            self.settle()
            tab.show_page(1)
            tab.set_zoom(2)
            tab._render_current()
            self.settle()
            tab.view.verticalScrollBar().setValue(250)
            state = tab.capture_view_state()
            editor = module.new_window(str(source), workspace_mode="editor")
            self.settle()
            editing = editor._tabs.currentWidget()
            editing.doc.add_text_box(1, (72, 100), "Saved change")
            editing.mark_dirty()
            with patch.object(QMessageBox, "critical") as errors:
                self.assertTrue(editing.save())
            errors.assert_not_called()
            self.settle()
            self.assertIn("Saved change", tab.doc._doc[1].get_text())
            self.assertEqual(tab.page_index, state["page"])
            self.assertEqual(tab.view.zoom, state["zoom"])
            self.assertAlmostEqual(tab.capture_view_state()["vertical"],
                                   state["vertical"], places=2)
            self.assertFalse(editing._dirty)
            self.assertFalse(tab._dirty)

    def test_failed_replace_preserves_edits_and_reopens_reader(self):
        with self.document_windows() as (module, source):
            original = source.read_bytes()
            reader = module.new_window(workspace_mode="reader")
            tab = reader.open_in_tab(str(source))
            self.settle()
            editor = module.new_window(str(source), workspace_mode="editor")
            self.settle()
            editing = editor._tabs.currentWidget()
            editing.doc.add_text_box(1, (72, 100), "Keep unsaved")
            editing.mark_dirty()
            with patch("pdfeditor.core.os.replace", side_effect=PermissionError("locked")), \
                    patch("pdfeditor.annots.QMessageBox.critical"):
                self.assertFalse(editing.save())
            self.settle()
            self.assertTrue(editing._dirty)
            self.assertIn("Keep unsaved", editing.doc._doc[1].get_text())
            self.assertNotIn("Keep unsaved", tab.doc._doc[1].get_text())
            self.assertEqual(source.read_bytes(), original)
            self.assertEqual(list(source.parent.glob(".spdf-save-*")), [])
            self.assertTrue(editing.save())
            self.settle()
            self.assertIn("Keep unsaved", tab.doc._doc[1].get_text())

    def test_save_as_does_not_redirect_original_reader(self):
        with self.document_windows() as (module, source):
            original = source.read_bytes()
            reader = module.new_window(workspace_mode="reader")
            tab = reader.open_in_tab(str(source))
            self.settle()
            editor = module.new_window(str(source), workspace_mode="editor")
            self.settle()
            editing = editor._tabs.currentWidget()
            editing.doc.add_text_box(1, (72, 100), "New copy")
            editing.mark_dirty()
            target = source.with_name("copy.pdf")
            with patch("pdfeditor.annots.QFileDialog.getSaveFileName",
                       return_value=(str(target), "PDF")), \
                    patch("pdfeditor.annots.choose_save_options", return_value=(False, False)):
                self.assertTrue(editing.save_as_dialog())
            self.settle()
            self.assertEqual(editing.doc.path, str(target))
            self.assertEqual(tab.doc.path, str(source))
            self.assertEqual(source.read_bytes(), original)
            self.assertTrue(target.exists())

    def test_editor_respects_pdf_edit_permissions(self):
        import pymupdf as fitz
        with self.document_windows() as (module, source):
            protected = source.with_name("protected.pdf")
            with fitz.open(source) as pdf:
                pdf.save(protected, encryption=fitz.PDF_ENCRYPT_AES_256,
                         owner_pw="owner", user_pw="reader",
                         permissions=fitz.PDF_PERM_COPY | fitz.PDF_PERM_PRINT)
            reader = module.new_window(workspace_mode="reader")
            with patch("pdfeditor.legacy_app.QInputDialog.getText", return_value=("reader", True)):
                tab = reader.open_in_tab(str(protected))
                self.settle()
                with patch("pdfeditor.legacy_app.QMessageBox.critical") as error:
                    editor = module.new_window(str(protected), workspace_mode="editor")
                    self.settle()
            self.assertEqual(editor._tabs.count(), 0)
            error.assert_called_once()
            self.assertTrue(tab.doc.read_only)

    def test_text_edit_properties_undo_and_failed_operation_rollback(self):
        from PyQt5.QtCore import QPointF
        from PyQt5.QtWidgets import QDialog
        with self.document_windows() as (module, source):
            editor = module.new_window(workspace_mode="editor")
            tab = editor.open_in_tab(str(source))
            self.settle()
            from PyQt5.QtGui import QColor
            tab.open_page_editor()
            tab._add_text_box_at(QPointF(72, 180))
            session = tab._inline_text
            session.input.setText("Blue text")
            session.size.setValue(18)
            session.color = QColor(0, 0, 255)
            self.assertTrue(session.commit())
            self.assertTrue(tab._dirty)
            spans = tab.doc.spans(0)
            added = next(span for span in spans if "Blue text" in span["text"])
            self.assertAlmostEqual(added["size"], 18)
            self.assertEqual(added["rgb"], (0, 0, 1))
            tab.undo()
            self.assertNotIn("Blue text", tab.doc._doc[0].get_text())
            tab.redo()
            self.assertIn("Blue text", tab.doc._doc[0].get_text())
            history = len(tab._undo_stack)

            def failing_edit():
                tab.doc.delete_page(1)
                raise ValueError("test failure after mutation")

            with patch("pdfeditor.editing.QMessageBox.warning"):
                self.assertFalse(tab._perform_text_edit(failing_edit))
            self.assertEqual(tab.doc.page_count, 2)
            self.assertEqual(len(tab._undo_stack), history)
            self.assertIn("Blue text", tab.doc._doc[0].get_text())

    def test_text_edit_dialog_defaults_and_cancelled_color(self):
        from PyQt5.QtGui import QColor
        from pdfeditor.text_edit_dialog import TextEditDialog
        dialog = TextEditDialog(text="Sample", size=14, color=(1, 0, 0), replacing=True)
        self.assertEqual(dialog.values(), ("Sample", 14, (1, 0, 0)))
        with patch("pdfeditor.text_edit_dialog.QColorDialog.getColor", return_value=QColor()):
            dialog.choose_color()
        self.assertEqual(dialog.values()[2], (1, 0, 0))
        dialog.close()

    def test_internal_module_window_disables_all_update_entry_points(self):
        from PyQt5.QtCore import Qt
        from PyQt5.QtWidgets import QAction, QStatusBar
        from pdfeditor.legacy_app import AppWindow

        with patch("pdfeditor.legacy_app.settings.ui_language", return_value="en"):
            window = AppWindow()
        menu_texts = [action.text() for action in window.findChildren(QAction)]

        self.assertFalse(window.updates_enabled)
        self.assertIsNone(window._update_service)
        self.assertIsNone(window._recovery_store)
        self.assertEqual(
            window.findChildren(
                QStatusBar, options=Qt.FindDirectChildrenOnly), [])
        self.assertFalse(window.check_for_updates(manual=True))
        self.assertNotIn("Check for Updates...", menu_texts)
        self.assertNotIn("Display Renderer", menu_texts)
        window.close()

    def test_standalone_window_keeps_update_feature(self):
        from PyQt5.QtWidgets import QAction
        from pdfeditor.legacy_app import AppWindow

        cleanup_flag = getattr(self.app, "_spdf_update_cleanup_started", None)
        if hasattr(self.app, "_spdf_update_cleanup_started"):
            del self.app._spdf_update_cleanup_started
        try:
            cleanup_patch = patch(
                "pdfeditor.legacy_app.GitHubUpdateService.cleanup_downloads")
            with patch("pdfeditor.legacy_app.settings.automatic_update_check_due",
                       return_value=False), patch(
                           "pdfeditor.legacy_app.settings.ui_language",
                           return_value="en"), cleanup_patch as cleanup:
                window = AppWindow(updates_enabled=True)
            cleanup.assert_called_once()
        finally:
            if cleanup_flag is None:
                if hasattr(self.app, "_spdf_update_cleanup_started"):
                    del self.app._spdf_update_cleanup_started
            else:
                self.app._spdf_update_cleanup_started = cleanup_flag
        menu_texts = [action.text() for action in window.findChildren(QAction)]

        self.assertTrue(window.updates_enabled)
        self.assertIsNotNone(window._update_service)
        self.assertIn("Check for Updates...", menu_texts)
        self.assertIn("Preferences…", menu_texts)
        self.assertIn("Display Renderer", menu_texts)
        window.close()

    def test_view_menu_has_renderer_and_live_cache_settings_for_document(self):
        from PyQt5.QtWidgets import QMenu
        from pdfeditor import settings
        from pdfeditor.gpu_report import failure_diagnostic
        with self.document_windows() as (module, source), \
                patch('pdfeditor.legacy_app.settings.automatic_update_check_due', return_value=False):
            window = module.new_window(str(source), updates_enabled=True, workspace_mode='reader')
            self.app.processEvents()
            tab = window._tabs.currentWidget()
            renderer = next(action.menu() for section in tab._menubar.actions() if section.menu()
                            for action in section.menu().actions()
                            if action.menu() and action.text() == 'Display Renderer')
            actions = {action.text(): action for action in renderer.actions()}
            expected_gpu = (
                'GPU (DirectX 12)'
                if getattr(module._probe_gpu_backend(), 'is_dx12', False)
                else 'GPU (Direct2D)'
            )
            self.assertIn(expected_gpu, actions)
            preview = actions['CPU preview before the first GPU frame']
            report = actions['Report GPU fallback…']
            self.assertFalse(preview.isChecked())
            preview.trigger()
            self.assertTrue(settings.gpu_cpu_preview())
            self.assertTrue(tab.view._gpu_cpu_preview)
            preview.trigger()
            self.assertFalse(settings.gpu_cpu_preview())
            self.assertFalse(tab.view._gpu_cpu_preview)
            with patch.object(tab.view, '_render_mode', 'auto'), \
                    patch('pdfeditor.gpu_report.show_gpu_report') as show, \
                    patch.object(tab.view, 'render_diagnostic', return_value={
                        'mode': 'fallback', 'reason': r'unsupported shading in C:\Private\sample.pdf'}):
                info = failure_diagnostic(tab.view, 0)
                self.assertIsNotNone(info)
                with patch.object(window, '_gpu_fallback_report_context', return_value=(tab, info)), \
                        patch.object(tab, 'zoom_percent', return_value=100):
                    renderer.aboutToShow.emit()
                    self.assertTrue(report.isEnabled())
                    report.trigger()
                body = show.call_args.args[1]
                self.assertIn('Unsupported PDF scene (shading)', body)
                self.assertNotIn('sample.pdf', body)
                self.assertNotIn('Private', body)
            menus = {m.title(): m for m in renderer.findChildren(QMenu)}
            cache = menus["Vector page cache (RAM)"]
            self.assertTrue(menus["Disk cache (pages and previews)"].toolTipsVisible())
            with patch.object(tab.view, 'apply_render_cache_settings') as apply:
                next(action for action in cache.actions() if action.text() == '2048 MB').trigger()
                self.assertEqual(settings.render_cache_mb(), 2048)
                apply.assert_called_once()

    def test_start_page_identifies_reader_and_editor_and_store_keeps_renderer_menu(self):
        from PyQt5.QtWidgets import QAction
        from pdfeditor.i18n import localize
        with self.document_windows() as (module, _source):
            for mode, expected in (('reader', localize('Reader mode', '읽기 모드')),
                                   ('editor', localize('Editor mode', '편집 모드'))):
                window = module.new_window(force_new=True, workspace_mode=mode, updates_enabled=False,
                                           standalone=True)
                self.assertEqual(window._start_page.mode_label.text(), expected)
                self.assertIn('Display Renderer', [a.text() for a in window.findChildren(QAction)])
                self.assertIn('Vector page cache (RAM)', [a.text() for a in window.findChildren(QAction)])
                self.assertIn('Disk cache (pages and previews)', [a.text() for a in window.findChildren(QAction)])
                self.assertIsNone(window._update_service)

    def test_cpu_comparison_session_opens_reader_without_gpu_or_saved_setting_changes(self):
        from pdfeditor import settings
        with self.document_windows() as (module, source):
            settings.set_render_backend("gpu")
            original = Path(settings.PATH).read_bytes()
            with patch.dict(os.environ, {"LEAFLET_RENDER_BACKEND": "cpu"}):
                window = module.new_window(str(source), workspace_mode="reader")
                self.settle()
                view = window._tabs.currentWidget().view
                self.assertEqual(view._render_mode, "cpu")
                self.assertFalse(view._d2d_requested)
                self.assertIsNone(view._gpu_surface)
                self.assertEqual(view.render_device, "cpu")
            self.assertEqual(Path(settings.PATH).read_bytes(), original)

    def test_home_workspace_switch_and_view_appearance_stay_out_of_embedded_windows(self):
        from PyQt5.QtWidgets import QMenu
        with self.document_windows() as (module, source):
            for mode, handler in (('reader', 'open_editor'), ('editor', 'open_reader')):
                window = module.new_window(force_new=True, workspace_mode=mode)
                button = window._start_page.switch_mode_button
                self.assertFalse(button.isHidden())
                with patch.object(window, handler) as switch:
                    button.click()
                    switch.assert_called_once_with()
                self.assertIn(window._appearance_menu,
                    window._shell_menubar.findChildren(QMenu))
                tab = window.open_in_tab(str(source))
                self.assertIn(tab._appearance_menu, tab._menubar.findChildren(QMenu))
            embedded = module.new_window()
            self.assertTrue(embedded._start_page.switch_mode_button.isHidden())
            self.assertFalse(hasattr(embedded, '_appearance_menu'))
            with patch('pdfeditor.process_workspace.application_bridge') as bridge:
                embedded.switch_workspace('editor')
                bridge.assert_not_called()

    def test_empty_home_handoff_keeps_documents_opened_while_waiting(self):
        with self.document_windows() as (module, source):
            window = module.new_window(workspace_mode='reader')
            with patch.object(window, 'close') as close:
                window._complete_workspace_handoff(None)
                close.assert_called_once_with()
                close.reset_mock()
                window.open_in_tab(str(source))
                window._complete_workspace_handoff(None)
                close.assert_not_called()

    def test_renderer_choice_applies_to_existing_windows_without_restarting_or_losing_edits(self):
        from pdfeditor import settings
        with self.document_windows() as (module, source), \
                patch('pdfeditor.legacy_app.settings.automatic_update_check_due', return_value=False):
            first = module.new_window(str(source), updates_enabled=True, workspace_mode='reader')
            second = module.new_window(str(source), force_new=True, updates_enabled=True, workspace_mode='editor')
            self.settle()
            tabs = [window._tabs.currentWidget() for window in (first, second)]
            original = [tab.doc for tab in tabs]
            tabs[1].doc.add_note(0, 80, 100, 'Unsaved note')
            dirty = tabs[1].doc._doc.is_dirty
            with patch.object(module.QMessageBox, 'information') as restart_dialog:
                first._select_render_backend('cpu')
                restart_dialog.assert_not_called()
            self.assertEqual(settings.render_backend(), 'cpu')
            for tab, document in zip(tabs, original):
                self.assertIs(tab.doc, document)
                self.assertEqual(tab.view._render_mode, 'cpu')
                self.assertFalse(tab.view._d2d_requested)
            self.assertEqual(tabs[1].doc._doc.is_dirty, dirty)
            settings.set_render_backend('auto')  # Another process can update the startup preference.
            self.assertEqual(first._current_render_backend(), 'cpu')

    def test_unavailable_direct2d_cannot_be_selected(self):
        from PyQt5.QtWidgets import QAction
        from pdfeditor.legacy_app import AppWindow
        from pdfeditor.preferences_dialog import PreferencesDialog

        unavailable = SimpleNamespace(available=False, driver="none", is_dx12=False)
        with patch("pdfeditor.legacy_app._probe_gpu_backend", return_value=unavailable), \
                patch("pdfeditor.legacy_app.settings.automatic_update_check_due",
                      return_value=False), \
                patch("pdfeditor.legacy_app.settings.ui_language", return_value="en"):
            window = AppWindow(updates_enabled=True)
            dialog = PreferencesDialog(window, lambda: None)
        actions = {action.text(): action for action in dialog.findChildren(QAction)}
        self.assertIn("GPU (Direct2D)", actions)
        self.assertFalse(actions["GPU (Direct2D)"].isEnabled())
        dialog.close()
        window.close()

    def test_status_bar_page_input_jumps_and_clamps(self):
        import pymupdf as fitz
        with self.document_windows() as (app_mod, source):
            with fitz.open(source) as pdf:
                while pdf.page_count < 5:
                    pdf.new_page()
                pdf.save(source, incremental=True, encryption=fitz.PDF_ENCRYPT_KEEP)
            window = app_mod.AppWindow(workspace_mode="editor")
            tab = window.open_in_tab(str(source))
            self.app.processEvents()
            self.assertEqual(tab.page_index, 0)
            tab._page_input.setText("4")
            tab._page_input.returnPressed.emit()
            self.app.processEvents()
            self.assertEqual(tab.page_index, 3)
            tab._page_input.setText("999")
            tab._page_input.returnPressed.emit()
            self.app.processEvents()
            self.assertEqual(tab.page_index, 4)


if __name__ == "__main__":
    unittest.main()

class NativeEmbeddedModeTests(unittest.TestCase):
    def test_child_inherits_policy_and_opens_in_separate_process(self):
        from pdfeditor.app import new_window
        with patch("pdfeditor.app.subprocess.Popen") as launch:
            first = new_window("test.pdf", read_only=True)
            second = first.new_window()
            self.assertFalse(second.updates_enabled)
            self.assertEqual(launch.call_count, 2)
            for call in launch.call_args_list:
                command = call.args[0]
                self.assertEqual(Path(command[0]).name, "leaflet-qt.exe")
                self.assertIn("--embedded", command)
                self.assertIn("--read-only", command)

    def test_import_without_gui_bindings(self):
        import subprocess
        subprocess.run([sys.executable, "-B", "-S", "-c",
                        "from pdfeditor.app import AppWindow; assert not AppWindow().updates_enabled"],
                       check=True)

    def test_native_shell_embedded_readonly_policy(self):
        import json
        import os
        import subprocess
        import pymupdf
        exe = Path(__file__).resolve().parents[1] / "native" / "bin" / "qt_shell" / "leaflet-qt.exe"
        if os.name != "nt" or not exe.is_file():
            self.skipTest("leaflet-qt.exe is not built")
        with tempfile.TemporaryDirectory() as tmp:
            pdf = Path(tmp) / "embedded_policy.pdf"
            with pymupdf.open() as doc:
                doc.new_page(width=300, height=400).insert_text((30, 60), "Embedded Policy Test")
                doc.save(pdf)
            env = os.environ.copy()
            env.pop("QT_QPA_PLATFORM", None)
            env["LEAFLET_SMOKE_SETTINGS"] = str(Path(tmp) / "settings.json")
            proc = subprocess.run(
                [str(exe), "--embedded", "--read-only", "--smoke", str(pdf)],
                env=env,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=60,
            )
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            lines = [ln.strip() for ln in proc.stdout.splitlines() if ln.strip().startswith("{")]
            self.assertTrue(lines, proc.stdout)
            data = json.loads(lines[-1])
            self.assertTrue(data.get("ok"), data)
            self.assertTrue(data["embedded"])
            self.assertTrue(data["readOnly"])
            self.assertFalse(data["updaterEnabled"])
            self.assertTrue(data["editorBlocked"])


class NativeEmbeddedModeRuntimeTests(unittest.TestCase):
    def test_native_cpp_embedded_mode_runtime_suite(self):
        if os.name != "nt":
            self.skipTest("Windows native runtime test")
        from tests.test_native_runtime_regressions import _make_pdf, run_native_self_test
        with tempfile.TemporaryDirectory() as td:
            pdf = _make_pdf(Path(td) / "embedded.pdf", "Embedded", pages=1)
            data = run_native_self_test("embedded_mode", [str(pdf)], extra_flags=["--embedded"])
            self.assertTrue(data["ok"], data)
