"""Qt Quick reader must run even when Python Qt bindings are unavailable."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

import pymupdf

from pdfeditor.qt_reader import Reader


class QtReaderTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = Path(temp.name) / "테스트 문서.pdf"
        with pymupdf.open() as pdf:
            for n in range(2):
                page = pdf.new_page(width=240, height=320)
                page.insert_text((12, 24), f"Page {n}")
            pdf.save(self.path)

    def test_render_and_reject_stale_page(self):
        reader = Reader()
        self.addCleanup(reader.close)
        meta = reader.open(self.path)
        self.assertEqual(meta["pages"], 2)
        first = reader.image(1, 0, 320)
        self.assertTrue(first.startswith(b"\x89PNG"))
        self.assertNotEqual(first, reader.image(1, 1, 320))
        reader.open(self.path)
        for args in [(1, 0, 320), (2, 2, 320), (2, 1, 10000)]:
            with self.assertRaises(ValueError):
                reader.image(*args)

    @unittest.skipUnless(os.name == "nt", "Windows Qt runtime")
    def test_real_qml_launch_without_bindings(self):
        root = Path(__file__).resolve().parents[1]
        command = """import sys, runpy
class BlockBindings:
    def find_spec(self, name, *args):
        if name.startswith(('PyQt','PySide')):
            raise AssertionError(name)
sys.meta_path.insert(0, BlockBindings())
runpy.run_path('run.py',run_name='__main__')
"""
        result = subprocess.run([sys.executable, "-c", command, "--smoke",
                                 str(self.path)], cwd=root, timeout=55, capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        payload = json.loads(result.stdout.decode("utf-8", errors="replace").strip().splitlines()[-1])
        self.assertTrue(payload["ok"], payload)
