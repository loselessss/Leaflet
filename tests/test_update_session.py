import os
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import pymupdf


@unittest.skipUnless(os.name == "nt", "Windows DPAPI")
class SessionTests(unittest.TestCase):
    def test_update_handoff(self):
        from PyQt5.QtWidgets import QApplication, QMessageBox
        from PyQt5.QtTest import QTest
        from pdfeditor import app, update_session
        qt = QApplication.instance() or QApplication([])
        qt.setQuitOnLastWindowClosed(False)
        with tempfile.TemporaryDirectory() as tmp, patch.dict(os.environ, LOCALAPPDATA=tmp), \
                patch("pdfeditor.settings.PATH", str(Path(tmp) / "prefs.json")), \
                patch.object(app, "_app_windows", []) as windows, \
                patch.object(QMessageBox, "warning", side_effect=AssertionError), \
                patch.object(QMessageBox, "critical", side_effect=AssertionError):
            paths = []
            for i in range(3):
                path = Path(tmp) / f"{i}.pdf"
                with pymupdf.open() as pdf:
                    for _ in range(4):
                        pdf.new_page()
                    pdf.save(path)
                paths.append(str(path))
            def create(mode):
                return app.new_window(force_new=True, workspace_mode=mode,
                                      updates_enabled=False, standalone=True)
            def close():
                for w in list(windows):
                    w._update_handoff = True
                    w.close()
                QTest.qWait(100)
            try:
                reader = create("reader")
                tab = reader.open_in_tab(paths[0])
                reader.open_in_tab(paths[1])
                editor = create("editor")
                edit = editor.open_in_tab(paths[2])
                QTest.qWait(500)
                reader._tabs.setCurrentIndex(0)
                tab.set_sidebar_mode("bookmarks", persist=False)
                tab.doc.add_note(0, 20, 30, "unsaved")
                tab.mark_dirty()
                edit.doc._doc[0].insert_text((40, 50), "pending change")
                edit.mark_dirty()
                folder = update_session.capture(windows, reader)
                self.assertNotIn(b"pending change", (folder / "1-0.bin").read_bytes())
                close()
                first = create("reader")
                update_session.restore(first)
                QTest.qWait(500)
                self.assertEqual(len(windows), 2)
                self.assertEqual([first._tabs.widget(i).doc.path for i in range(2)], paths[:2])
                self.assertEqual(first._tabs.currentIndex(), 0)
                restored = first._tabs.widget(0)
                self.assertEqual(restored._sidebar_mode, "bookmarks")
                self.assertTrue(restored._dirty)
                self.assertTrue(restored.doc.can_undo_annotation)
                page = restored.doc._doc[0]
                self.assertEqual(next(page.annots()).info["content"], "unsaved")
                saved = windows[1]._tabs.widget(0)
                self.assertTrue(saved._dirty)
                self.assertIn("pending change", saved.doc._doc[0].get_text())
                self.assertFalse(folder.exists())
            finally:
                close()
