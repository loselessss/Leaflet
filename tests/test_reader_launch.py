"""Reader startup ignores the retired tray preference."""
import importlib.util
import os
from pathlib import Path
import subprocess
import sys
import unittest


@unittest.skipUnless(importlib.util.find_spec("PyQt5") is not None, "PyQt5 is required")
class ReaderLaunchTests(unittest.TestCase):
    def test_startup_opens_a_new_application_with_old_tray_setting(self):
        root = Path(__file__).resolve().parents[1]
        for entry in ("run.py", "run.pyw"):
            with self.subTest(entry=entry):
                code = """
import runpy, sys
from unittest.mock import patch
from pdfeditor import settings
settings._load = lambda: {"reader_resident": True}
sys.argv = [%r, "--workspace", "reader"]
class FreshApplication(Exception): pass
with patch("PyQt5.QtWidgets.QApplication.setAttribute", side_effect=FreshApplication):
    try:
        runpy.run_path(%r, run_name="__main__")
    except FreshApplication:
        print("fresh")
    else:
        raise AssertionError("new application was not reached")
""" % (entry, str(root / entry))
                result = subprocess.run([sys.executable, "-c", code], cwd=root,
                                        capture_output=True, text=True,
                                        env=dict(os.environ, QT_QPA_PLATFORM="offscreen"), timeout=20)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("fresh", result.stdout)
