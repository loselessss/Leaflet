"""Windowless startup must not invoke the deprecated fitz warning writer."""
import importlib.util
import subprocess
import sys
import unittest
from pathlib import Path


class StartupImportTests(unittest.TestCase):
    @unittest.skipUnless(importlib.util.find_spec("PyQt5") is not None, "PyQt5 is required")
    def test_empty_shell_then_pdf_then_ocr(self):
        code = """
import gc, os, sys, tempfile
from pathlib import Path
from unittest.mock import patch
os.environ["QT_QPA_PLATFORM"] = "offscreen"

def run():
    with tempfile.TemporaryDirectory() as root:
        os.environ["LOCALAPPDATA"] = root
        os.environ["USERPROFILE"] = root
        from PyQt5.QtWidgets import QApplication
        app = QApplication([])
        from pdfeditor.legacy_app import new_window
        from pdfeditor.update_session import restore
        from pdfeditor.filetypes import is_hwpx
        assert is_hwpx("sample.HWPX")
        window = new_window(workspace_mode="editor", standalone=True, updates_enabled=True)
        (Path(root) / "sPDF" / "update-sessions").mkdir(parents=True, exist_ok=True)
        restore(window)
        app.processEvents()
        deferred = {"pdfeditor.hwpx", "pdfeditor.hwpx_tab", "pdfeditor.ocr",
                    "pdfeditor.ocr_subprocess", "rapidocr", "onnxruntime", "pdfeditor.vl"}
        heavy = deferred | {"pymupdf", "pdfeditor.document_tab", "pdfeditor.editing",
                            "pdfeditor.viewer", "pdfeditor.core", "urllib.request"}
        assert not heavy.intersection(sys.modules), heavy.intersection(sys.modules)
        from pdfeditor.legacy_app import DocumentTab
        tab = DocumentTab(window)
        assert not deferred.intersection(sys.modules), deferred.intersection(sys.modules)
        with patch.object(tab, "_ocr_available", return_value=False):
            tab.ocr_current_page()
        assert "pdfeditor.ocr" in sys.modules
        assert not (deferred - {"pdfeditor.ocr"}).intersection(sys.modules)
        tab.close()
        tab.deleteLater()
        window.close()
        window.deleteLater()
        from PyQt5.QtCore import QEvent
        app.sendPostedEvents(None, QEvent.DeferredDelete)
        app.processEvents()
        del tab, window
        gc.collect()
        app.sendPostedEvents(None, QEvent.DeferredDelete)
        app.processEvents()
        if hasattr(app, "_leaflet_update"):
            delattr(app, "_leaflet_update")
        app.quit()
        del app
        gc.collect()

run()
"""
        result = subprocess.run(
            [sys.executable, "-c", code], cwd=Path(__file__).resolve().parents[1],
            capture_output=True, text=True, timeout=40)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_editor_import_with_invalid_console_handles(self):
        code = """
import sys
class InvalidConsole:
    encoding = 'utf-8'
    def write(self, text):
        raise OSError(22, 'Invalid argument')
    def flush(self):
        pass
sys.stdout = sys.stderr = InvalidConsole()
try:
    import pdfeditor.app
    assert 'fitz' not in sys.modules
finally:
    sys.stdout, sys.stderr = sys.__stdout__, sys.__stderr__
"""
        result = subprocess.run(
            [sys.executable, "-c", code], cwd=Path(__file__).resolve().parents[1],
            capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
