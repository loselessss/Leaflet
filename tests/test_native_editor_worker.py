import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest

import pymupdf

from pdfeditor.native_editor_worker import execute


class EditorTests(unittest.TestCase):
    def setUp(self):
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.source = Path(tmp.name) / "source.pdf"
        self.output = self.source.with_name("result.pdf")
        with pymupdf.open() as doc:
            for text in ("one", "two"):
                doc.new_page().insert_text((72, 72), text)
            doc.save(self.source)
        self.request = dict(source=str(self.source), output=str(self.output))

    def test_replay_and_undo(self):
        before = self.source.read_bytes()
        ops = [dict(action="move", page=0, target=1),
               dict(action="rotate", page=1, degrees=90),
               dict(action="delete", page=0)]
        for n in (3, 2, 1, 0, 3):
            execute(dict(self.request, operations=ops[:n]))
            with pymupdf.open(self.output) as result:
                self.assertEqual(len(result), 1 if n == 3 else 2)
                self.assertEqual(result[-1].rotation, 90 if n >= 2 else 0)
                self.assertEqual(result[-1].get_text().strip(), "one" if n else "two")
        self.assertEqual(self.source.read_bytes(), before)

    def test_failures_leave_files_unchanged(self):
        self.output.write_bytes(b"previous")
        for op in [dict(page=5, action="delete"), dict(page=0, action="unknown")]:
            with self.assertRaises(ValueError):
                execute(dict(self.request, operations=[op]))
        self.assertEqual(self.output.read_bytes(), b"previous")
        with self.assertRaises(ValueError):
            execute(dict(self.request, output=str(self.source)))

    def test_worker_without_gui(self):
        code = ("import sys; sys.modules['PyQt5']=None; "
                "from pdfeditor.native_editor_worker import main; sys.exit(main())")
        result = subprocess.run([sys.executable, "-B", "-c", code],
                                input=json.dumps(dict(self.request, spans=0)).encode(),
                                capture_output=True, check=True)
        self.assertEqual(json.loads(result.stdout)["texts"], ["one"])
