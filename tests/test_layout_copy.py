import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from pdfeditor.layout_text import text_in_layout_order


def word(text, x, y, block=0, line=0, number=0):
    return (x, y, x + 15, y + 10, text, block, line, number)


class LayoutOrderTests(unittest.TestCase):
    def test_columns_overlap_and_unassigned_preserve_every_original_word(self):
        words = [word("R1", 210, 10, 0), word("L2", 10, 40, 1),
                 word("L1", 10, 10, 1, 1), word("R2", 210, 40, 0, 1),
                 word("foot", 10, 300, 2)]
        regions = [(0, 0, 100, 100, "text"), (200, 0, 300, 100, "text"),
                   (0, 0, 400, 200, "picture")]
        text = text_in_layout_order(words, regions)
        self.assertEqual(text, "L1 L2\n\nR1 R2\n\nfoot")
        self.assertCountEqual(text.split(), [w[4] for w in words])

    def test_selection_and_empty_layout(self):
        words = [word("only", 20, 40), word("selected", 40, 40, number=1)]
        self.assertEqual(text_in_layout_order(words, []), "only selected")

    def test_worker_entry_is_headless_and_plain_read_does_not_load_models(self):
        code = ('import pymupdf,sys; d=pymupdf.open(); p=d.new_page(); '
                'p.get_text(); p.get_pixmap(); '
                'assert "onnxruntime" not in sys.modules; '
                'assert "pymupdf.layout" not in sys.modules')
        subprocess.run([sys.executable, "-c", code], check=True, capture_output=True, timeout=30)
        with tempfile.TemporaryDirectory() as directory:
            request, result = Path(directory) / "request.json", Path(directory) / "result.json"
            request.write_text(json.dumps(dict(pdf="missing.pdf", page=0)), encoding="utf-8")
            code = ('import sys; from pdfeditor.__main__ import main; '
                    'sys.argv=["leaflet","--pdf-layout-worker",*sys.argv[1:]]; '
                    '\ntry: main()\nfinally: assert "PyQt5.QtCore" not in sys.modules')
            process = subprocess.run([sys.executable, "-c", code, str(request), str(result)],
                                     capture_output=True, timeout=30)
            self.assertEqual(process.returncode, 1, process.stderr.decode(errors="replace"))
            self.assertIn("error", json.loads(result.read_text(encoding="utf-8")))


if __name__ == "__main__":
    unittest.main()
