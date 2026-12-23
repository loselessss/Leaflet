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

    def test_annotations_bookmarks_and_in_place_save(self):
        with pymupdf.open(self.source) as doc:
            rect = doc[0].search_for("one")[0]
            highlight_rect = [rect.x0, rect.y0, rect.x1, rect.y1]
        ops = [
            dict(action="highlight", page=0, rects=[highlight_rect]),
            dict(action="note", page=0, x=120, y=120, text="first note"),
            dict(action="bookmark", page=0, text="Chapter 1"),
            dict(action="bookmark", page=1, text="Chapter 2"),
        ]
        execute(dict(source=str(self.source), in_place=True, operations=ops))
        with pymupdf.open(self.source) as doc:
            annot_rows = [(a.type[1], a.xref) for a in doc[0].annots()]
            types = {t for t, _ in annot_rows}
            self.assertIn("Highlight", types)
            self.assertIn("Text", types)
            note_xref = next(xref for t, xref in annot_rows if t == "Text")
            self.assertEqual(doc.get_toc(), [[1, "Chapter 1", 1], [1, "Chapter 2", 2]])

        execute(dict(source=str(self.source), in_place=True, operations=[
            dict(action="edit_note", page=0, xref=note_xref, text="updated note"),
            dict(action="rename_bookmark", index=0, title="Intro"),
            dict(action="reorder_bookmarks", order=[1, 0]),
        ]))
        with pymupdf.open(self.source) as doc:
            note = next(a for a in doc[0].annots() if a.xref == note_xref)
            self.assertEqual(note.info["content"], "updated note")
            self.assertEqual(doc.get_toc(), [[1, "Chapter 2", 2], [1, "Intro", 1]])

        execute(dict(source=str(self.source), in_place=True, operations=[
            dict(action="delete_annot", page=0, xref=note_xref),
            dict(action="delete_bookmark", index=0),
            dict(action="replace_bookmarks", entries=[[1, "Imported", 1], [2, "Section", 2]]),
        ]))
        with pymupdf.open(self.source) as doc:
            note_xrefs = [a.xref for a in doc[0].annots() if a.type[1] == "Text"]
            self.assertEqual(note_xrefs, [])
            self.assertEqual(doc.get_toc(), [[1, "Imported", 1], [2, "Section", 2]])

    def test_page_ops_save_options_and_tools(self):
        root = self.source.parent
        # Page ops: insert_blank, rotate_pages, reorder_pages, crop_pages, canvas_size, bleed,
        # binding_guides, watermark_pages, delete_pages
        ops = [
            dict(action="insert_blank", at=1, width=400, height=500),
            dict(action="rotate_pages", pages=[0, 2], degrees=90),
            dict(action="reorder_pages", order=[2, 1, 0]),
            dict(action="crop_pages", pages=[0], fractions=[0.05, 0.05, 0.95, 0.95]),
            dict(action="canvas_size", pages=[1], width=595.0, height=842.0),
            dict(action="bleed", pages=[1], left=8.5, top=8.5, right=8.5, bottom=8.5),
            dict(action="binding_guides", pages=[1], edge="left", offset=40.0, inset=12.0, dashed=True, mirror=True),
            dict(action="watermark_pages", pages=[0, 1], text="CONFIDENTIAL", fontsize=24, opacity=0.3, angle=-30),
            dict(action="delete_pages", pages=[2]),
        ]
        res = execute(dict(self.request, operations=ops, remove_metadata=True))
        self.assertEqual(res["pages"], 2)
        with pymupdf.open(self.output) as doc:
            self.assertEqual(doc.page_count, 2)
            self.assertIn("CONFIDENTIAL", doc[0].get_text())
            self.assertEqual(doc.metadata.get("title", ""), "")

        # inspect_spans
        span_res = execute(dict(tool="inspect_spans", source=str(self.source), page=0))
        self.assertTrue(span_res["spans"])
        self.assertEqual(span_res["spans"][0]["text"], "one")
        self.assertGreater(span_res["spans"][0]["size"], 0)

        # Save as Image PDF (forbid in_place)
        with self.assertRaises(ValueError):
            execute(dict(source=str(self.source), in_place=True, rasterize_dpi=150))
        img_pdf = root / "rasterized.pdf"
        rres = execute(dict(source=str(self.source), output=str(img_pdf), rasterize_dpi=150, remove_metadata=True))
        self.assertTrue(rres["rasterized"])
        with pymupdf.open(img_pdf) as doc:
            self.assertEqual(doc.page_count, 2)
            self.assertEqual(doc[0].get_text().strip(), "")

        # Compress
        compressed = root / "compressed.pdf"
        cres = execute(dict(tool="compress", source=str(self.source), output=str(compressed), preset="lossless"))
        self.assertTrue(compressed.is_file())
        self.assertGreater(cres["after_bytes"], 0)

        # Merge
        merged = root / "merged.pdf"
        mres = execute(dict(tool="merge", files=[str(self.source), str(compressed)], output=str(merged)))
        self.assertEqual(mres["pages"], 4)

        # Split
        split_dir = root / "split"
        sres = execute(dict(tool="split", source=str(merged), ranges="1-2;3-4", output_dir=str(split_dir)))
        self.assertEqual(len(sres["files"]), 2)
        self.assertTrue(all(Path(p).is_file() for p in sres["files"]))

        # Extract
        extracted = root / "extracted.pdf"
        eres = execute(dict(tool="extract", source=str(merged), pages=[0, 3], output=str(extracted)))
        self.assertEqual(eres["pages"], 2)

        # PDF -> Images -> PDF
        img_dir = root / "imgs"
        ires = execute(dict(tool="pdf_to_images", source=str(self.source), output_dir=str(img_dir), format="png", dpi=72))
        self.assertEqual(len(ires["files"]), 2)
        back_pdf = root / "from_imgs.pdf"
        bres = execute(dict(tool="images_to_pdf", files=ires["files"], output=str(back_pdf)))
        self.assertEqual(bres["pages"], 2)

    def test_worker_without_gui(self):
        code = ("import sys; sys.modules['PyQt5']=None; "
                "from pdfeditor.native_editor_worker import main; sys.exit(main())")
        result = subprocess.run([sys.executable, "-B", "-c", code],
                                input=json.dumps(dict(self.request, spans=0)).encode(),
                                capture_output=True, check=True)
        self.assertEqual(json.loads(result.stdout)["texts"], ["one"])
