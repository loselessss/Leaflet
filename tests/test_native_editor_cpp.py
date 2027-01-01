"""Parity tests for the native C++/Qt 6 leaflet-editor.exe worker."""
import base64
import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest

import pymupdf

EDITOR_EXE = Path(__file__).resolve().parents[1] / "native" / "bin" / "qt_shell" / "leaflet-editor.exe"


def run_editor(req, *, check=True):
    result = subprocess.run(
        [str(EDITOR_EXE)],
        input=json.dumps(req, ensure_ascii=False).encode("utf-8"),
        capture_output=True,
        timeout=60,
    )
    reply = json.loads(result.stdout.decode("utf-8")) if result.stdout else {}
    if check and (result.returncode != 0 or "error" in reply):
        raise AssertionError(f"leaflet-editor failed (rc={result.returncode}): {reply or result.stderr.decode(errors='replace')}")
    return result.returncode, reply


@unittest.skipUnless(
    EDITOR_EXE.is_file() or os.environ.get("LEAFLET_STRICT_NATIVE_TESTS") == "1",
    "leaflet-editor.exe not built",
)
class NativeEditorCppTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not EDITOR_EXE.is_file():
            raise AssertionError("leaflet-editor.exe not built (required under --strict-native)")
    def setUp(self):
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.source = self.root / "source.pdf"
        self.output = self.root / "result.pdf"
        with pymupdf.open() as doc:
            for text in ("one", "two"):
                doc.new_page().insert_text((72, 72), text)
            doc.save(self.source)
        self.request = dict(source=str(self.source), output=str(self.output))

    def test_replay_and_undo(self):
        before = self.source.read_bytes()
        ops = [
            dict(action="move", page=0, target=1),
            dict(action="rotate", page=1, degrees=90),
            dict(action="delete", page=0),
        ]
        for n in (3, 2, 1, 0, 3):
            run_editor(dict(self.request, operations=ops[:n]))
            with pymupdf.open(self.output) as result:
                self.assertEqual(len(result), 1 if n == 3 else 2)
                self.assertEqual(result[-1].rotation, 90 if n >= 2 else 0)
                self.assertEqual(result[-1].get_text().strip(), "one" if n else "two")
        self.assertEqual(self.source.read_bytes(), before)

    def test_failures_and_encryption_guard(self):
        self.output.write_bytes(b"previous")
        for op in [dict(page=5, action="delete"), dict(page=0, action="unknown")]:
            rc, reply = run_editor(dict(self.request, operations=[op]), check=False)
            self.assertNotEqual(rc, 0)
            self.assertIn("error", reply)
        self.assertEqual(self.output.read_bytes(), b"previous")

        rc, reply = run_editor(dict(self.request, output=str(self.source)), check=False)
        self.assertNotEqual(rc, 0)
        self.assertIn("error", reply)

        rc, reply = run_editor(dict(source=str(self.source), in_place=True, rasterize_dpi=150), check=False)
        self.assertNotEqual(rc, 0)
        self.assertIn("error", reply)

        enc_path = self.root / "encrypted.pdf"
        with pymupdf.open() as doc:
            doc.new_page().insert_text((72, 72), "secret")
            doc.save(enc_path, encryption=pymupdf.PDF_ENCRYPT_AES_256, user_pw="pw", owner_pw="own")
        rc, reply = run_editor(dict(source=str(enc_path), output=str(self.root / "enc_out.pdf"), operations=[]), check=False)
        self.assertNotEqual(rc, 0)
        self.assertIn("error", reply)

    def test_annotations_bookmarks_and_in_place_save(self):
        with pymupdf.open(self.source) as doc:
            rect = doc[0].search_for("one")[0]
            highlight_rect = [rect.x0, rect.y0, rect.x1, rect.y1]
        ops = [
            dict(action="highlight", page=0, rects=[highlight_rect]),
            dict(action="note", page=0, x=120, y=120, text="첫 번째 메모"),
            dict(action="bookmark", page=0, text="제1장"),
            dict(action="bookmark", page=1, text="Chapter 2"),
        ]
        run_editor(dict(source=str(self.source), in_place=True, operations=ops))
        with pymupdf.open(self.source) as doc:
            annot_rows = [(a.type[1], a.xref, a.info.get("content", ""), a.rect) for a in doc[0].annots()]
            types = {t for t, _, _, _ in annot_rows}
            self.assertIn("Highlight", types)
            self.assertIn("Text", types)
            hl_row = next(r for r in annot_rows if r[0] == "Highlight")
            self.assertLess(abs(hl_row[3].y0 - highlight_rect[1]), 10.0)
            note_row = next(r for r in annot_rows if r[0] == "Text")
            self.assertEqual(note_row[2], "첫 번째 메모")
            self.assertLess(abs(note_row[3].y0 - 120.0), 10.0)
            note_xref = note_row[1]
            self.assertEqual(doc.get_toc(), [[1, "제1장", 1], [1, "Chapter 2", 2]])

        run_editor(dict(source=str(self.source), in_place=True, operations=[
            dict(action="edit_note", page=0, xref=note_xref, text="수정된 메모"),
            dict(action="rename_bookmark", index=0, title="서론"),
            dict(action="reorder_bookmarks", order=[1, 0]),
        ]))
        with pymupdf.open(self.source) as doc:
            note = next(a for a in doc[0].annots() if a.xref == note_xref)
            self.assertEqual(note.info["content"], "수정된 메모")
            self.assertEqual(doc.get_toc(), [[1, "Chapter 2", 2], [1, "서론", 1]])

        run_editor(dict(source=str(self.source), in_place=True, operations=[
            dict(action="reorder_bookmarks", order=[[1, 1], [2, 0]]),
        ]))
        with pymupdf.open(self.source) as doc:
            self.assertEqual(doc.get_toc(), [[1, "서론", 1], [2, "Chapter 2", 2]])

        run_editor(dict(source=str(self.source), in_place=True, operations=[
            dict(action="delete_annot", page=0, xref=note_xref),
            dict(action="delete_bookmark", index=0),
            dict(action="replace_bookmarks", entries=[[1, "가져옴", 1], [2, "섹션", 2]]),
        ]))
        with pymupdf.open(self.source) as doc:
            note_xrefs = [a.xref for a in doc[0].annots() if a.type[1] == "Text"]
            self.assertEqual(note_xrefs, [])
            self.assertEqual(doc.get_toc(), [[1, "가져옴", 1], [2, "섹션", 2]])

    def test_page_ops_save_options_and_text(self):
        extra = self.root / "extra.pdf"
        with pymupdf.open() as doc:
            doc.new_page().insert_text((72, 72), "inserted page")
            doc.save(extra)

        ops = [
            dict(action="insert_blank", at=1, width=400, height=500),
            dict(action="rotate_pages", pages=[0, 2], degrees=90),
            dict(action="reorder_pages", order=[2, 1, 0]),
            dict(action="crop_pages", pages=[0], fractions=[0.05, 0.05, 0.95, 0.95]),
            dict(action="canvas_size", pages=[1], width=595.0, height=842.0),
            dict(action="bleed", pages=[1], left=8.5, top=8.5, right=8.5, bottom=8.5),
            dict(action="binding_guides", pages=[1], edge="left", offset=40.0, inset=12.0, dashed=True, mirror=True),
            dict(action="watermark_pages", pages=[0, 1], text="CONFIDENTIAL", fontsize=24, opacity=0.3, angle=-30),
            dict(action="text", page=1, x=72, y=150, text="한글 테스트 ABC", size=14),
            dict(action="ocr", page=1, items=[[72, 200, 260, 220, "영수증 12345"]]),
            dict(action="insert", page=0, file=str(extra)),
            dict(action="delete_pages", pages=[3]),
        ]
        _, res = run_editor(dict(self.request, operations=ops, remove_metadata=True))
        self.assertEqual(res["pages"], 3)
        with pymupdf.open(self.output) as doc:
            self.assertEqual(doc.page_count, 3)
            self.assertIn("CONFIDENTIAL", doc[0].get_text())
            self.assertIn("inserted page", doc[1].get_text())
            self.assertIn("한글 테스트", doc[2].get_text())
            self.assertIn("영수증", doc[2].get_text())
            self.assertIn("12345", doc[2].get_text())
            self.assertEqual(doc.metadata.get("title", ""), "")

        # inspect_spans + spans + replace
        _, span_res = run_editor(dict(tool="inspect_spans", source=str(self.source), page=0))
        self.assertTrue(span_res["spans"])
        self.assertEqual(span_res["spans"][0]["text"], "one")

        _, texts_res = run_editor(dict(self.request, spans=0))
        self.assertEqual(texts_res["texts"], ["one"])

        replaced = self.root / "replaced.pdf"
        run_editor(dict(
            source=str(self.source),
            output=str(replaced),
            operations=[dict(action="replace", page=0, index=0, original="one", text="replaced", size=11)],
        ))
        with pymupdf.open(replaced) as doc:
            txt = doc[0].get_text()
            self.assertIn("replaced", txt)
            self.assertNotIn("one", txt)

        # Save as image PDF
        img_pdf = self.root / "rasterized.pdf"
        _, rres = run_editor(dict(source=str(self.source), output=str(img_pdf), rasterize_dpi=150, remove_metadata=True))
        self.assertTrue(rres["rasterized"])
        with pymupdf.open(img_pdf) as doc:
            self.assertEqual(doc.page_count, 2)
            self.assertEqual(doc[0].get_text().strip(), "")

        # Save options: remove_editing_data & illustrator_compatible
        meta_src = self.root / "meta_src.pdf"
        with pymupdf.open() as doc:
            page = doc.new_page()
            page.insert_text((72, 72), "clean me")
            doc.xref_set_key(page.xref, "SPDFObjects", "[]")
            doc.xref_set_key(page.xref, "PieceInfo", "<</Illustrator <</Private (x)>>>>")
            doc.save(meta_src)

        kept_ai = self.root / "kept_ai.pdf"
        run_editor(dict(
            source=str(meta_src),
            output=str(kept_ai),
            operations=[],
            remove_editing_data=True,
            illustrator_compatible=False,
        ))
        with pymupdf.open(kept_ai) as doc:
            self.assertEqual(doc.xref_get_key(doc[0].xref, "SPDFObjects")[0], "null")
            self.assertNotEqual(doc.xref_get_key(doc[0].xref, "PieceInfo/Illustrator")[0], "null")

        stripped_ai = self.root / "stripped_ai.pdf"
        run_editor(dict(
            source=str(meta_src),
            output=str(stripped_ai),
            operations=[],
            illustrator_compatible=True,
        ))
        with pymupdf.open(stripped_ai) as doc:
            self.assertEqual(doc.xref_get_key(doc[0].xref, "PieceInfo/Illustrator")[0], "null")

    def test_tools_roundtrip(self):
        # Compress (all 3 presets)
        for preset in ("lossless", "balanced", "strong"):
            comp = self.root / f"comp_{preset}.pdf"
            _, cres = run_editor(dict(tool="compress", source=str(self.source), output=str(comp), preset=preset))
            self.assertTrue(comp.is_file())
            self.assertGreater(cres["after_bytes"], 0)

        # Merge
        merged = self.root / "merged.pdf"
        _, mres = run_editor(dict(tool="merge", files=[str(self.source), str(self.source)], output=str(merged)))
        self.assertEqual(mres["pages"], 4)

        # Split
        split_dir = self.root / "split"
        _, sres = run_editor(dict(tool="split", source=str(merged), ranges="1-2;3,4", output_dir=str(split_dir)))
        self.assertEqual(len(sres["files"]), 2)
        self.assertTrue(all(Path(p).is_file() for p in sres["files"]))

        # Extract
        extracted = self.root / "extracted.pdf"
        _, eres = run_editor(dict(tool="extract", source=str(merged), pages=[0, 3], output=str(extracted)))
        self.assertEqual(eres["pages"], 2)

        # PDF -> Images (png + jpeg) -> Images -> PDF
        for fmt in ("png", "jpeg"):
            img_dir = self.root / f"imgs_{fmt}"
            _, ires = run_editor(dict(tool="pdf_to_images", source=str(self.source), output_dir=str(img_dir), format=fmt, dpi=72))
            self.assertEqual(len(ires["files"]), 2)
            back = self.root / f"from_{fmt}.pdf"
            _, bres = run_editor(dict(tool="images_to_pdf", files=ires["files"], output=str(back)))
            self.assertEqual(bres["pages"], 2)

        # BMP via Qt QImage -> PDF
        bmp_path = self.root / "sample.bmp"
        from PIL import Image
        Image.new("RGB", (32, 24), (20, 120, 220)).save(bmp_path, format="BMP")
        bmp_pdf = self.root / "from_bmp.pdf"
        _, bres = run_editor(dict(tool="images_to_pdf", files=[str(bmp_path)], output=str(bmp_pdf)))
        self.assertEqual(bres["pages"], 1)
        with pymupdf.open(bmp_pdf) as doc:
            self.assertEqual(doc.page_count, 1)
            self.assertAlmostEqual(doc[0].rect.width, 32.0, delta=0.5)
            self.assertAlmostEqual(doc[0].rect.height, 24.0, delta=0.5)

    def test_scanned_text_background_cleanup_and_opaque_text_box(self):
        # Create a warm-tinted scanned PDF with dark baked-in text + invisible OCR layer.
        paper_rgb = (245, 238, 220)
        scan_pdf = self.root / "warm_scan.pdf"
        with pymupdf.open() as tmp_doc, pymupdf.open() as scan:
            p = tmp_doc.new_page(width=400, height=160)
            p.draw_rect(p.rect, color=None, fill=tuple(c / 255.0 for c in paper_rgb))
            p.insert_text((40, 90), "OLD SCAN", fontsize=28, color=(0.05, 0.05, 0.05))
            pix = p.get_pixmap(matrix=pymupdf.Matrix(2.0, 2.0), alpha=False)
            sp = scan.new_page(width=400, height=160)
            sp.insert_image(p.rect, pixmap=pix)
            sp.insert_text((40, 90), "OLD SCAN", fontsize=28, render_mode=3)
            scan.save(scan_pdf)

        _, span_res = run_editor(dict(tool="inspect_spans", source=str(scan_pdf), page=0))
        self.assertTrue(span_res["spans"])
        self.assertTrue(span_res["spans"][0].get("is_scanned"), f"Expected is_scanned=True: {span_res}")

        cleaned = self.root / "warm_scan_replaced.pdf"
        run_editor(dict(
            source=str(scan_pdf),
            output=str(cleaned),
            operations=[
                dict(
                    action="replace",
                    page=0,
                    index=0,
                    original=span_res["spans"][0]["text"],
                    text="NEW TEXT",
                    size=28,
                    clean_background=True,
                ),
                dict(
                    action="text",
                    page=0,
                    x=40,
                    y=135,
                    text="ADDED LABEL",
                    size=14,
                    bg=[1.0, 1.0, 1.0],
                ),
            ],
        ))
        with pymupdf.open(cleaned) as doc:
            text = doc[0].get_text()
            self.assertIn("NEW TEXT", text)
            self.assertNotIn("OLD SCAN", text)
            self.assertIn("ADDED LABEL", text)
            # Sample a pixel inside the cleaned cover strip (top-left of bbox margin) to verify warm paper color.
            pix = doc[0].get_pixmap(matrix=pymupdf.Matrix(1.0, 1.0), alpha=False)
            sample = pix.pixel(42, 65)
            for got, want in zip(sample, paper_rgb):
                self.assertLess(abs(got - want), 25, f"Background tone mismatch: {sample} vs {paper_rgb}")

    def test_daemon_mode_multiple_requests_and_quit(self):
        out_pdf = self.root / "daemon_out.pdf"
        proc = subprocess.Popen(
            [str(EDITOR_EXE), "--daemon"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        try:
            def send(payload):
                line = (json.dumps(payload, ensure_ascii=False) + "\n").encode("utf-8")
                proc.stdin.write(line)
                proc.stdin.flush()
                raw = proc.stdout.readline()
                if not raw:
                    self.fail(f"daemon closed early; stderr={proc.stderr.read().decode(errors='replace')}")
                return json.loads(raw.decode("utf-8"))

            r1 = send(dict(tool="inspect_spans", source=str(self.source), page=0))
            self.assertNotIn("error", r1)
            self.assertEqual(r1["spans"][0]["text"], "one")

            r2 = send(dict(
                source=str(self.source),
                output=str(out_pdf),
                operations=[dict(action="text", page=0, x=72, y=140, text="DAEMON OK", size=14)],
            ))
            self.assertNotIn("error", r2)
            self.assertTrue(out_pdf.is_file())

            r3 = send(dict(tool="inspect_spans", source=str(out_pdf), operations=[], page=0))
            self.assertNotIn("error", r3)
            self.assertTrue(any("DAEMON OK" in s["text"] for s in r3["spans"]), r3)

            r4 = send(dict(cmd="quit"))
            self.assertTrue(r4.get("ok"))
            self.assertEqual(proc.wait(timeout=10), 0)
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=5)
            for stream in (proc.stdin, proc.stdout, proc.stderr):
                if stream is not None:
                    stream.close()

    def test_acroform_inspect_and_fill_all_widget_types(self):
        form_pdf = self.root / "form.pdf"
        filled_pdf = self.root / "form_filled.pdf"
        with pymupdf.open() as doc:
            page = doc.new_page(width=595, height=842)

            w_text = pymupdf.Widget()
            w_text.field_type = pymupdf.PDF_WIDGET_TYPE_TEXT
            w_text.field_name = "name_ko"
            w_text.rect = pymupdf.Rect(50, 50, 260, 82)
            w_text.field_value = ""
            page.add_widget(w_text)

            w_multi = pymupdf.Widget()
            w_multi.field_type = pymupdf.PDF_WIDGET_TYPE_TEXT
            w_multi.field_name = "notes"
            w_multi.field_flags = pymupdf.PDF_TX_FIELD_IS_MULTILINE
            w_multi.rect = pymupdf.Rect(50, 95, 260, 155)
            w_multi.field_value = ""
            page.add_widget(w_multi)

            w_chk = pymupdf.Widget()
            w_chk.field_type = pymupdf.PDF_WIDGET_TYPE_CHECKBOX
            w_chk.field_name = "agree"
            w_chk.rect = pymupdf.Rect(50, 175, 72, 197)
            w_chk.field_value = False
            page.add_widget(w_chk)

            w_combo = pymupdf.Widget()
            w_combo.field_type = pymupdf.PDF_WIDGET_TYPE_COMBOBOX
            w_combo.field_name = "dept"
            w_combo.rect = pymupdf.Rect(50, 220, 240, 248)
            w_combo.choice_values = ["연구팀", "개발팀", "기획팀"]
            w_combo.field_value = "연구팀"
            page.add_widget(w_combo)

            w_list = pymupdf.Widget()
            w_list.field_type = pymupdf.PDF_WIDGET_TYPE_LISTBOX
            w_list.field_name = "role"
            w_list.rect = pymupdf.Rect(50, 265, 240, 325)
            w_list.choice_values = ["Leader", "Member", "Reviewer"]
            w_list.field_value = "Leader"
            page.add_widget(w_list)

            w_ro = pymupdf.Widget()
            w_ro.field_type = pymupdf.PDF_WIDGET_TYPE_TEXT
            w_ro.field_name = "locked"
            w_ro.field_flags = pymupdf.PDF_FIELD_IS_READ_ONLY
            w_ro.rect = pymupdf.Rect(50, 345, 240, 372)
            w_ro.field_value = "fixed"
            page.add_widget(w_ro)

            w_rad = pymupdf.Widget()
            w_rad.field_type = pymupdf.PDF_WIDGET_TYPE_RADIOBUTTON
            w_rad.field_name = "choice"
            w_rad.rect = pymupdf.Rect(50, 390, 72, 412)
            w_rad.button_caption = "A"
            w_rad.field_value = False
            page.add_widget(w_rad)

            doc.save(form_pdf)

        _, insp = run_editor(dict(tool="inspect_widgets", source=str(form_pdf), page=-1))
        self.assertTrue(insp["has_widgets"])
        self.assertTrue(insp["editable"])
        self.assertFalse(insp["encrypted"])
        by_name = {w["name"]: w for w in insp["widgets"]}
        self.assertEqual(by_name["name_ko"]["type"], "text")
        self.assertTrue(by_name["notes"]["multiline"])
        self.assertEqual(by_name["agree"]["type"], "checkbox")
        self.assertFalse(by_name["agree"]["checked"])
        self.assertEqual(by_name["dept"]["type"], "combobox")
        self.assertEqual(by_name["dept"]["options"], ["연구팀", "개발팀", "기획팀"])
        self.assertEqual(by_name["role"]["type"], "listbox")
        self.assertTrue(by_name["locked"]["readonly"])
        self.assertEqual(by_name["choice"]["type"], "radio")

        # Readonly update must fail cleanly.
        rc, err = run_editor(dict(
            source=str(form_pdf),
            output=str(filled_pdf),
            operations=[dict(action="set_form_field", page=0, xref=by_name["locked"]["xref"], value="hacked")],
        ), check=False)
        self.assertNotEqual(rc, 0)
        self.assertIn("error", err)

        # Fill all editable widgets including Korean text.
        run_editor(dict(
            source=str(form_pdf),
            output=str(filled_pdf),
            operations=[dict(action="fill_form", fields=[
                dict(action="set_form_field", page=0, xref=by_name["name_ko"]["xref"], value="홍길동 123"),
                dict(action="set_form_field", page=0, xref=by_name["notes"]["xref"], value="첫 줄\n둘째 줄"),
                dict(action="set_form_field", page=0, xref=by_name["agree"]["xref"], toggle=True),
                dict(action="set_form_field", page=0, xref=by_name["dept"]["xref"], value="개발팀"),
                dict(action="set_form_field", page=0, xref=by_name["role"]["xref"], value="Reviewer"),
                dict(action="set_form_field", page=0, xref=by_name["choice"]["xref"], checked=True),
            ])],
        ))

        _, after = run_editor(dict(tool="inspect_widgets", source=str(filled_pdf), page=0))
        after_by_name = {w["name"]: w for w in after["widgets"]}
        self.assertEqual(after_by_name["name_ko"]["value"], "홍길동 123")
        self.assertEqual(after_by_name["notes"]["value"], "첫 줄\n둘째 줄")
        self.assertTrue(after_by_name["agree"]["checked"])
        self.assertEqual(after_by_name["dept"]["value"], "개발팀")
        self.assertEqual(after_by_name["role"]["value"], "Reviewer")
        self.assertTrue(after_by_name["choice"]["checked"])

        # Verify Korean text and checkbox appearance actually render ink pixels.
        with pymupdf.open(filled_pdf) as doc:
            page = doc[0]
            text_clip = pymupdf.Rect(52, 52, 258, 80)
            pix_t = page.get_pixmap(clip=text_clip, matrix=pymupdf.Matrix(2, 2), alpha=False)
            dark_t = sum(
                1 for i in range(0, len(pix_t.samples), 3)
                if pix_t.samples[i] < 120 and pix_t.samples[i + 1] < 120 and pix_t.samples[i + 2] < 120
            )
            self.assertGreater(dark_t, 50, f"Expected rendered Korean glyphs in text field, got {dark_t} dark px")

            chk_clip = pymupdf.Rect(50, 175, 72, 197)
            pix_c = page.get_pixmap(clip=chk_clip, matrix=pymupdf.Matrix(2, 2), alpha=False)
            dark_c = sum(
                1 for i in range(0, len(pix_c.samples), 3)
                if pix_c.samples[i] < 120 and pix_c.samples[i + 1] < 120 and pix_c.samples[i + 2] < 120
            )
            self.assertGreater(dark_c, 20, f"Expected rendered checkmark in checkbox, got {dark_c} dark px")

        # Encrypted PDF inspect must report encrypted=True without error.
        enc_pdf = self.root / "enc_form.pdf"
        with pymupdf.open() as doc:
            doc.new_page().insert_text((72, 72), "secret")
            doc.save(enc_pdf, encryption=pymupdf.PDF_ENCRYPT_AES_256, user_pw="pw", owner_pw="own")
        _, enc_insp = run_editor(dict(tool="inspect_widgets", source=str(enc_pdf), page=-1))
        self.assertTrue(enc_insp["encrypted"])
        self.assertFalse(enc_insp["editable"])
        self.assertFalse(enc_insp["has_widgets"])

    def test_stamp_image_transparency_rotation_and_undo(self):
        src_pdf = self.root / "stamp_src.pdf"
        out_pdf = self.root / "stamp_out.pdf"
        undo_pdf = self.root / "stamp_undo.pdf"
        with pymupdf.open() as doc:
            p0 = doc.new_page(width=400, height=300)
            # Bright green stripe behind the first stamp rect
            p0.draw_rect(pymupdf.Rect(40, 40, 180, 180), color=(0.0, 0.85, 0.2), fill=(0.0, 0.85, 0.2))
            p1 = doc.new_page(width=400, height=300)
            p1.set_rotation(90)
            doc.save(src_pdf)

        # Synthetic 60x60 RGB PNG: white background + solid red circle in center
        size = 60
        samples = bytearray(size * size * 3)
        for y in range(size):
            for x in range(size):
                dx, dy = x - size / 2.0, y - size / 2.0
                off = (y * size + x) * 3
                if dx * dx + dy * dy <= (size * 0.28) ** 2:
                    samples[off:off + 3] = bytes((220, 20, 20))
                else:
                    samples[off:off + 3] = bytes((255, 255, 255))
        stamp_png = pymupdf.Pixmap(pymupdf.csRGB, size, size, bytes(samples), False).tobytes("png")
        b64 = base64.b64encode(stamp_png).decode("ascii")

        ops = [
            dict(action="stamp_image", page=0, rect=[60, 60, 160, 160],
                 image_base64=b64, opacity=1.0, remove_white_bg=True, bg_threshold=232),
            dict(action="stamp_image", page=0, rect=[220, 60, 320, 160],
                 image_base64=b64, opacity=0.9, remove_white_bg=True, bg_threshold=232),
            dict(action="stamp_image", page=1, rect=[40, 40, 120, 120],
                 image_base64=b64, opacity=1.0, remove_white_bg=True, bg_threshold=232),
        ]
        run_editor(dict(source=str(src_pdf), output=str(out_pdf), operations=ops))

        with pymupdf.open(out_pdf) as doc:
            pix0 = doc[0].get_pixmap(matrix=pymupdf.Matrix(1, 1), alpha=False)
            # Corner inside first stamp box must show green background through transparent white area.
            corner = pix0.pixel(64, 64)
            self.assertGreater(corner[1], 170, f"Expected transparent background over green stripe, got {corner}")
            self.assertLess(corner[0], 60, f"Expected transparent background over green stripe, got {corner}")
            # Center of both stamps must be red (no XObject name collision).
            c1 = pix0.pixel(110, 110)
            c2 = pix0.pixel(270, 110)
            self.assertGreater(c1[0], 170, f"Expected red stamp 1 center, got {c1}")
            self.assertGreater(c2[0], 170, f"Expected red stamp 2 center, got {c2}")

            # Rotated page (90°): display center (80, 80) must be red; opposite corner must remain white.
            pix1 = doc[1].get_pixmap(matrix=pymupdf.Matrix(1, 1), alpha=False)
            r_center = pix1.pixel(80, 80)
            r_far = pix1.pixel(220, 320)
            self.assertGreater(r_center[0], 170, f"Expected red stamp on rotated page at (80,80), got {r_center}")
            self.assertGreater(r_far[1], 240, f"Expected untouched white area on rotated page, got {r_far}")

        # Undo replay (0 ops) leaves page 0 stripe clean with no red pixels.
        run_editor(dict(source=str(src_pdf), output=str(undo_pdf), operations=[]))
        with pymupdf.open(undo_pdf) as doc:
            pix_u = doc[0].get_pixmap(matrix=pymupdf.Matrix(1, 1), alpha=False)
            center_u = pix_u.pixel(110, 110)
            self.assertGreater(center_u[1], 170, f"Expected clean green stripe after undo, got {center_u}")
            self.assertLess(center_u[0], 60, f"Expected no red stamp after undo, got {center_u}")

    def test_hwpx_inspect_and_save_text_and_memos(self):
        import zipfile

        hwpx_path = self.root / "sample.hwpx"
        out_path = self.root / "sample_edited.hwpx"
        section_xml = (
            '<?xml version="1.0" encoding="UTF-8"?>'
            '<hs:sec xmlns:hs="http://www.hancom.co.kr/hwpml/2011/section" '
            'xmlns:hp="http://www.hancom.co.kr/hwpml/2011/paragraph">'
            '<hp:p><hp:run><hp:t>원본 본문 문장</hp:t>'
            '<hp:ctrl><hp:fieldBegin id="42" type="MEMO" name="" editable="1" dirty="0" zorder="-1" fieldid="42" metaTag="">'
            '<hp:parameters cnt="1" name=""><hp:stringParam name="Author">테스터</hp:stringParam></hp:parameters>'
            '<hp:subList id=""><hp:p><hp:run><hp:t>기존 메모</hp:t></hp:run></hp:p></hp:subList>'
            '</hp:fieldBegin></hp:ctrl>'
            '<hp:ctrl><hp:fieldEnd beginIDRef="42" fieldid="42"/></hp:ctrl>'
            '</hp:run></hp:p>'
            '<hp:tbl><hp:tr><hp:tc><hp:p><hp:run><hp:t>표 셀 텍스트</hp:t></hp:run></hp:p></hp:tc></hp:tr></hp:tbl>'
            '</hs:sec>'
        ).encode("utf-8")
        with zipfile.ZipFile(hwpx_path, "w") as zf:
            zf.writestr("mimetype", "application/hwp+zip", compress_type=zipfile.ZIP_STORED)
            zf.writestr("Contents/section0.xml", section_xml, compress_type=zipfile.ZIP_DEFLATED)
            zf.writestr("META-INF/keep.txt", "unchanged", compress_type=zipfile.ZIP_DEFLATED)

        _, insp = run_editor(dict(tool="hwpx_inspect", source=str(hwpx_path)))
        self.assertEqual(len(insp["runs"]), 2)
        self.assertEqual(insp["runs"][0]["text"], "원본 본문 문장")
        self.assertFalse(insp["runs"][0]["cell"])
        self.assertEqual(insp["runs"][1]["text"], "표 셀 텍스트")
        self.assertTrue(insp["runs"][1]["cell"])
        self.assertEqual(len(insp["memos"]), 1)
        self.assertEqual(insp["memos"][0]["author"], "테스터")
        self.assertEqual(insp["memos"][0]["text"], "기존 메모")

        run_editor(dict(
            tool="hwpx_save",
            source=str(hwpx_path),
            output=str(out_path),
            text_edits=[
                dict(index=0, text="수정된 본문 <확인>"),
                dict(index=1, text="수정된 표 셀"),
            ],
            memo_edits=[dict(index=0, text="수정된 메모")],
            memo_adds=[dict(run_index=1, author="Leaflet", text="새로 추가한 메모")],
        ))

        with zipfile.ZipFile(out_path, "r") as zf:
            self.assertEqual(zf.namelist()[0], "mimetype")
            self.assertEqual(zf.getinfo("mimetype").compress_type, zipfile.ZIP_STORED)
            self.assertEqual(zf.read("META-INF/keep.txt"), b"unchanged")

        _, after = run_editor(dict(tool="hwpx_inspect", source=str(out_path)))
        self.assertEqual(after["runs"][0]["text"], "수정된 본문 <확인>")
        self.assertEqual(after["runs"][1]["text"], "수정된 표 셀")
        self.assertEqual(len(after["memos"]), 2)
        self.assertEqual(after["memos"][0]["text"], "수정된 메모")
        self.assertEqual(after["memos"][1]["author"], "Leaflet")
        self.assertEqual(after["memos"][1]["text"], "새로 추가한 메모")

        # Delete memo 0
        del_out = self.root / "sample_del.hwpx"
        run_editor(dict(tool="hwpx_save", source=str(out_path), output=str(del_out), memo_deletes=[0]))
        _, after_del = run_editor(dict(tool="hwpx_inspect", source=str(del_out)))
        self.assertEqual(len(after_del["memos"]), 1)
        self.assertEqual(after_del["memos"][0]["author"], "Leaflet")

        # Reject legacy binary OLE2 .hwp file cleanly
        hwp_fake = self.root / "legacy.hwp"
        hwp_fake.write_bytes(b"\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1" + b"\x00" * 64)
        rc, err = run_editor(dict(tool="hwpx_inspect", source=str(hwp_fake)), check=False)
        self.assertNotEqual(rc, 0)
        self.assertIn("error", err)

    def test_existing_image_and_object_arrange_ops(self):
        src_pdf = self.root / "obj_src.pdf"
        out_pdf = self.root / "obj_out.pdf"
        moved_pdf = self.root / "obj_moved.pdf"
        del_pdf = self.root / "obj_del.pdf"

        # Solid blue 40x40 image placed at top-left (30, 30, 90, 90)
        blue_samples = bytes((20, 40, 220)) * (40 * 40)
        blue_png = pymupdf.Pixmap(pymupdf.csRGB, 40, 40, blue_samples, False).tobytes("png")
        with pymupdf.open() as doc:
            p = doc.new_page(width=400, height=300)
            p.insert_image(pymupdf.Rect(30, 30, 90, 90), stream=blue_png)
            doc.save(src_pdf)

        _, insp0 = run_editor(dict(tool="inspect_objects", source=str(src_pdf), page=0))
        existing_imgs = [o for o in insp0["objects"] if o["existing"] and o["kind"] == "image"]
        self.assertEqual(len(existing_imgs), 1, insp0)
        img_id = existing_imgs[0]["id"]

        # Add a red rectangle + custom font text ("tiro") + move existing image rightwards
        run_editor(dict(
            source=str(src_pdf),
            output=str(out_pdf),
            operations=[
                dict(action="add_rect", page=0, id="r1", rect=[200, 150, 300, 220],
                     stroke=[0.9, 0.1, 0.1], fill=[1.0, 0.85, 0.85], line_width=2.0),
                dict(action="text", page=0, x=30, y=260, text="Times Sample",
                     size=16, font="tiro", color=[0.1, 0.5, 0.1]),
            ],
        ))
        _, insp1 = run_editor(dict(tool="inspect_objects", source=str(out_pdf), page=0))
        ids = {o["id"] for o in insp1["objects"]}
        self.assertIn("r1", ids)
        self.assertTrue(any(o["existing"] for o in insp1["objects"]))

        # Move existing image to (180, 30, 240, 90) and rectangle r1 to (50, 160, 150, 220)
        run_editor(dict(
            source=str(out_pdf),
            output=str(moved_pdf),
            operations=[
                dict(action="move_object", page=0, id=img_id, rect=[180, 30, 240, 90]),
                dict(action="move_object", page=0, id="r1", rect=[50, 160, 150, 220]),
            ],
        ))
        with pymupdf.open(moved_pdf) as doc:
            pix = doc[0].get_pixmap(matrix=pymupdf.Matrix(1, 1), alpha=False)
            # Old blue image spot must now be white; new spot must be blue!
            old_px = pix.pixel(60, 60)
            new_px = pix.pixel(210, 60)
            self.assertGreater(old_px[0], 230, f"Expected white at old image spot, got {old_px}")
            self.assertGreater(new_px[2], 170, f"Expected blue at moved image spot, got {new_px}")
            self.assertLess(new_px[0], 60, f"Expected blue at moved image spot, got {new_px}")
            # Moved rectangle fill check at (100, 190)
            rect_px = pix.pixel(100, 190)
            self.assertGreater(rect_px[0], 230, f"Expected pink fill in moved rect, got {rect_px}")
            self.assertLess(rect_px[1], 230, f"Expected pink fill in moved rect, got {rect_px}")
            self.assertIn("Times Sample", doc[0].get_text())

        # Delete rectangle r1 and existing image
        run_editor(dict(
            source=str(moved_pdf),
            output=str(del_pdf),
            operations=[
                dict(action="delete_object", page=0, id="r1"),
                dict(action="delete_object", page=0, id=img_id),
            ],
        ))
        with pymupdf.open(del_pdf) as doc:
            pix_d = doc[0].get_pixmap(matrix=pymupdf.Matrix(1, 1), alpha=False)
            self.assertGreater(pix_d.pixel(210, 60)[0], 240)
            self.assertGreater(pix_d.pixel(100, 190)[1], 240)

    def test_bleed_canvas_size_and_crop_rotated_pages(self):
        src = self.root / "geometry_src.pdf"
        cropped = self.root / "cropped.pdf"
        bled = self.root / "bled.pdf"
        resized = self.root / "resized.pdf"
        with pymupdf.open() as doc:
            p0 = doc.new_page(width=400, height=600)
            p0.insert_text((40, 80), "Normal Page")
            p1 = doc.new_page(width=400, height=600)
            p1.insert_text((40, 80), "Rotated Page")
            p1.set_rotation(90)
            doc.save(src)

        orig_bytes = src.read_bytes()
        crop_op = {"action": "crop_pages", "pages": [0, 1], "fractions": [0.1, 0.1, 0.9, 0.9]}
        run_editor(dict(source=str(src), output=str(cropped), operations=[crop_op]))
        with pymupdf.open(cropped) as doc:
            self.assertAlmostEqual(doc[0].rect.width, 320.0, delta=1.0)
            self.assertAlmostEqual(doc[0].rect.height, 480.0, delta=1.0)
            # Rotated 90° page displayed size was 600x400 -> 0.8 scale = 480x320.
            self.assertAlmostEqual(doc[1].rect.width, 480.0, delta=1.0)
            self.assertAlmostEqual(doc[1].rect.height, 320.0, delta=1.0)

        bleed_op = {"action": "bleed", "pages": [0], "left": 9.0, "top": 9.0, "right": 9.0, "bottom": 9.0}
        run_editor(dict(source=str(src), output=str(bled), operations=[bleed_op]))
        with pymupdf.open(bled) as doc:
            self.assertAlmostEqual(doc[0].mediabox.width, 418.0, delta=1.0)
            self.assertAlmostEqual(doc[0].mediabox.height, 618.0, delta=1.0)
            self.assertAlmostEqual(doc[0].bleedbox.width, 418.0, delta=1.0)
            self.assertAlmostEqual(doc[0].bleedbox.height, 618.0, delta=1.0)
            self.assertAlmostEqual(doc[0].trimbox.width, 400.0, delta=1.0)
            self.assertAlmostEqual(doc[0].trimbox.height, 600.0, delta=1.0)
            self.assertAlmostEqual(doc[0].rect.width, 400.0, delta=1.0)
            self.assertAlmostEqual(doc[0].rect.height, 600.0, delta=1.0)

        canvas_op = {"action": "canvas_size", "pages": [0], "width": 500.0, "height": 700.0}
        run_editor(dict(source=str(src), output=str(resized), operations=[crop_op, canvas_op]))
        with pymupdf.open(resized) as doc:
            self.assertAlmostEqual(doc[0].rect.width, 500.0, delta=1.0)
            self.assertAlmostEqual(doc[0].rect.height, 700.0, delta=1.0)

        # Invalid page index must fail without modifying source.
        bad = self.root / "bad_geom.pdf"
        rc, reply = run_editor(dict(source=str(src), output=str(bad), operations=[
            {"action": "canvas_size", "pages": [99], "width": 500.0, "height": 700.0}
        ]), check=False)
        self.assertNotEqual(rc, 0)
        self.assertIn("error", reply)
        self.assertEqual(src.read_bytes(), orig_bytes)
        self.assertFalse(bad.exists())

    def test_bookmark_hierarchy_rename_reorder_delete_and_undo(self):
        src = self.root / "bm_src.pdf"
        out_reordered = self.root / "bm_reordered.pdf"
        out_deleted = self.root / "bm_deleted.pdf"
        out_undo = self.root / "bm_undo.pdf"
        with pymupdf.open() as doc:
            doc.new_page(width=400, height=600).insert_text((40, 80), "P1")
            doc.new_page(width=400, height=600).insert_text((40, 80), "P2")
            doc.save(src)

        ops = [
            {"action": "replace_bookmarks", "entries": [
                [1, "Ch 1", 1],
                [2, "Sec 1.1", 1],
                [1, "Ch 2", 2],
            ]},
            {"action": "rename_bookmark", "index": 1, "title": "Sec 1.1 Renamed"},
            {"action": "reorder_bookmarks", "order": [[1, 2], [1, 0], [2, 1]]},
        ]
        run_editor(dict(source=str(src), output=str(out_reordered), operations=ops))
        with pymupdf.open(out_reordered) as doc:
            self.assertEqual(doc.get_toc(), [
                [1, "Ch 2", 2],
                [1, "Ch 1", 1],
                [2, "Sec 1.1 Renamed", 1],
            ])

        run_editor(dict(source=str(src), output=str(out_deleted),
                        operations=[*ops, {"action": "delete_bookmark", "index": 1}]))
        with pymupdf.open(out_deleted) as doc:
            self.assertEqual(doc.get_toc(), [[1, "Ch 2", 2]])

        # Undo via replay restores the full hierarchy.
        run_editor(dict(source=str(src), output=str(out_undo), operations=ops))
        with pymupdf.open(out_undo) as doc:
            self.assertEqual(doc.get_toc(), [
                [1, "Ch 2", 2],
                [1, "Ch 1", 1],
                [2, "Sec 1.1 Renamed", 1],
            ])

    def test_save_options_rasterize_illustrator_and_encrypted_guard(self):
        src = self.root / "save_opt_src.pdf"
        out_rast = self.root / "save_opt_rast.pdf"
        enc_src = self.root / "save_opt_enc.pdf"
        enc_out = self.root / "save_opt_enc_out.pdf"
        with pymupdf.open() as doc:
            doc.new_page(width=300, height=400).insert_text((30, 60), "Secret Vector Text")
            doc.set_metadata({"author": "SecretAuthor", "title": "SecretTitle"})
            doc.save(src)
        orig_bytes = src.read_bytes()

        _, res = run_editor(dict(
            source=str(src),
            output=str(out_rast),
            operations=[],
            rasterize_dpi=150,
            remove_metadata=True,
        ))
        self.assertTrue(res.get("rasterized"))
        self.assertEqual(src.read_bytes(), orig_bytes)
        with pymupdf.open(out_rast) as doc:
            self.assertEqual(doc.page_count, 1)
            self.assertEqual(doc[0].get_text().strip(), "")
            self.assertFalse((doc.metadata or {}).get("author"))

        # Rasterizing in place must be rejected.
        rc, reply = run_editor(dict(source=str(src), in_place=True, operations=[], rasterize_dpi=150), check=False)
        self.assertNotEqual(rc, 0)
        self.assertIn("error", reply)

        # Encrypted PDF must reject rasterized save cleanly.
        with pymupdf.open(src) as doc:
            doc.save(enc_src, encryption=pymupdf.PDF_ENCRYPT_AES_256, user_pw="u", owner_pw="o")
        enc_bytes = enc_src.read_bytes()
        rc, reply = run_editor(
            dict(source=str(enc_src), output=str(enc_out), operations=[], rasterize_dpi=150), check=False)
        self.assertNotEqual(rc, 0)
        self.assertIn("error", reply)
        self.assertEqual(enc_src.read_bytes(), enc_bytes)
        self.assertFalse(enc_out.exists())

    def test_empty_user_password_pdf_permissions(self):
        editable_enc = self.root / "empty_pw_editable.pdf"
        editable_out = self.root / "empty_pw_editable_out.pdf"
        locked_enc = self.root / "empty_pw_locked.pdf"
        locked_out = self.root / "empty_pw_locked_out.pdf"

        perms_allow = pymupdf.PDF_PERM_MODIFY | pymupdf.PDF_PERM_PRINT | pymupdf.PDF_PERM_COPY
        with pymupdf.open() as doc:
            doc.new_page(width=300, height=400).insert_text((30, 60), "Open Edit Allowed")
            doc.save(editable_enc, encryption=pymupdf.PDF_ENCRYPT_AES_256,
                     user_pw="", owner_pw="owner", permissions=perms_allow)
        run_editor(dict(
            source=str(editable_enc),
            output=str(editable_out),
            operations=[{"action": "rotate", "page": 0, "degrees": 90}],
        ))
        with pymupdf.open(editable_out) as doc:
            self.assertEqual(doc[0].rotation, 90)

        with pymupdf.open() as doc:
            doc.new_page(width=300, height=400).insert_text((30, 60), "Locked Edit")
            doc.save(locked_enc, encryption=pymupdf.PDF_ENCRYPT_AES_256,
                     user_pw="", owner_pw="owner", permissions=pymupdf.PDF_PERM_PRINT)
        locked_bytes = locked_enc.read_bytes()
        rc, reply = run_editor(dict(
            source=str(locked_enc),
            output=str(locked_out),
            operations=[{"action": "rotate", "page": 0, "degrees": 90}],
        ), check=False)
        self.assertNotEqual(rc, 0)
        self.assertIn("권한", reply.get("error", ""))
        self.assertIn("소유자 암호", reply.get("error", ""))
        self.assertIn("제한된 권한", reply.get("error", ""))
        self.assertIn("인쇄", reply.get("error", ""))
        self.assertEqual(locked_enc.read_bytes(), locked_bytes)
        self.assertFalse(locked_out.exists())

    def test_pdfa_save_and_detection(self):
        src = self.root / "pdfa_src.pdf"
        out_vec = self.root / "pdfa_vec.pdf"
        out_rast = self.root / "pdfa_rast.pdf"
        enc_src = self.root / "pdfa_enc.pdf"
        enc_out = self.root / "pdfa_enc_out.pdf"

        with pymupdf.open() as doc:
            page = doc.new_page(width=400, height=500)
            page.draw_rect(pymupdf.Rect(30, 30, 370, 150), color=(0.1, 0.3, 0.7), fill=(0.9, 0.94, 1.0))
            page.insert_text((45, 90), "Archival Document Sample", fontsize=14)
            doc.set_metadata({"title": "Sample Archive", "author": "Leaflet QA"})
            doc.save(src)
        orig_bytes = src.read_bytes()

        # Non-PDF/A source must report false.
        _, pre = run_editor(dict(tool="inspect_pdfa", source=str(src)))
        self.assertFalse(pre["is_pdfa"])
        self.assertEqual(pre["pdfa"], "")

        # Vector PDF/A-2b export.
        _, res = run_editor(dict(
            source=str(src),
            output=str(out_vec),
            operations=[],
            save_pdfa=True,
            title_hint="Sample Archive",
        ))
        self.assertEqual(res.get("pdfa"), "PDF/A-2b")
        self.assertTrue(out_vec.is_file())
        self.assertEqual(src.read_bytes(), orig_bytes)

        # Detection via both inspect_pdfa and inspect_widgets.
        _, post = run_editor(dict(tool="inspect_pdfa", source=str(out_vec)))
        self.assertTrue(post["is_pdfa"])
        self.assertEqual(post["pdfa"], "PDF/A-2b")
        _, widgets = run_editor(dict(tool="inspect_widgets", source=str(out_vec), page=-1))
        self.assertEqual(widgets.get("pdfa"), "PDF/A-2b")

        # Validate XMP Metadata & OutputIntents sRGB ICC profile via PyMuPDF.
        with pymupdf.open(out_vec) as doc:
            xmp = doc.get_xml_metadata()
            self.assertIn("pdfaid:part>2<", xmp)
            self.assertIn("pdfaid:conformance>B<", xmp)
            self.assertIn("http://www.aiim.org/pdfa/ns/id/", xmp)
            cat_xref = doc.pdf_catalog()
            oi_kind, oi_val = doc.xref_get_key(cat_xref, "OutputIntents")
            self.assertEqual(oi_kind, "array", (oi_kind, oi_val))
            import re
            m = re.search(r"(\d+)\s+0\s+R", oi_val)
            self.assertIsNotNone(m, oi_val)
            oi_xref = int(m.group(1))
            s_kind, s_val = doc.xref_get_key(oi_xref, "S")
            self.assertEqual((s_kind, s_val), ("name", "/GTS_PDFA1"))
            dp_kind, dp_val = doc.xref_get_key(oi_xref, "DestOutputProfile")
            self.assertEqual(dp_kind, "xref", (dp_kind, dp_val))
            icc_xref = int(re.search(r"(\d+)\s+0\s+R", dp_val).group(1))
            self.assertEqual(doc.xref_get_key(icc_xref, "N"), ("int", "3"))
            icc_bytes = doc.xref_stream(icc_xref)
            self.assertGreaterEqual(len(icc_bytes), 128)
            self.assertEqual(icc_bytes[36:40], b"acsp")

        # Combined save_pdfa + rasterize_dpi.
        _, rast_res = run_editor(dict(
            source=str(src),
            output=str(out_rast),
            operations=[],
            save_pdfa=True,
            rasterize_dpi=150,
        ))
        self.assertTrue(rast_res.get("rasterized"))
        self.assertEqual(rast_res.get("pdfa"), "PDF/A-2b")
        _, rast_chk = run_editor(dict(tool="inspect_pdfa", source=str(out_rast)))
        self.assertEqual(rast_chk["pdfa"], "PDF/A-2b")

        # Reject in_place PDF/A save.
        rc, err = run_editor(dict(source=str(src), in_place=True, operations=[], save_pdfa=True), check=False)
        self.assertNotEqual(rc, 0)
        self.assertIn("error", err)

        # Reject encrypted PDF/A save.
        with pymupdf.open(src) as doc:
            doc.save(enc_src, encryption=pymupdf.PDF_ENCRYPT_AES_256, user_pw="pw", owner_pw="own")
        rc, err = run_editor(
            dict(source=str(enc_src), output=str(enc_out), password="pw", operations=[], save_pdfa=True),
            check=False,
        )
        self.assertNotEqual(rc, 0)
        self.assertIn("PDF/A", err.get("error", ""))
        self.assertFalse(enc_out.exists())

    def test_duplicate_pages_and_insert_pdf_at_zero(self):
        base = self.root / "org_base.pdf"
        extra = self.root / "org_extra.pdf"
        out_dup = self.root / "org_dup.pdf"
        out_ins = self.root / "org_ins.pdf"
        with pymupdf.open() as doc:
            for label in ("PageA", "PageB", "PageC"):
                p = doc.new_page(width=400, height=500)
                p.insert_text((40, 80), label)
            doc.save(base)
        with pymupdf.open() as doc:
            for label in ("Front1", "Front2"):
                p = doc.new_page(width=400, height=500)
                p.insert_text((40, 80), label)
            doc.save(extra)

        rc, res = run_editor(dict(
            source=str(base),
            output=str(out_dup),
            operations=[dict(action="duplicate_pages", pages=[0, 2])],
        ))
        self.assertEqual(rc, 0, res)
        self.assertEqual(res.get("pages"), 5)
        with pymupdf.open(out_dup) as doc:
            texts = [p.get_text().strip() for p in doc]
        self.assertEqual(texts, ["PageA", "PageA", "PageB", "PageC", "PageC"])

        rc, res = run_editor(dict(
            source=str(base),
            output=str(out_ins),
            operations=[dict(action="insert_pdf", at=0, file=str(extra))],
        ))
        self.assertEqual(rc, 0, res)
        self.assertEqual(res.get("pages"), 5)
        with pymupdf.open(out_ins) as doc:
            texts = [p.get_text().strip() for p in doc]
        self.assertEqual(texts, ["Front1", "Front2", "PageA", "PageB", "PageC"])

    def test_p0_overlay_and_ocr_do_not_nest_q_or_corrupt_multistream(self):
        import re

        src = self.root / "multistream.pdf"
        out = self.root / "multistream_ocr.pdf"
        with pymupdf.open() as doc:
            page = doc.new_page(width=400, height=600)
            s0 = doc.get_new_xref()
            doc.update_object(s0, "<<>>")
            doc.update_stream(s0, b"q\n1 0 0 1 10 10 cm\n")
            s1 = doc.get_new_xref()
            doc.update_object(s1, "<<>>")
            doc.update_stream(s1, b"0 0 100 50 re S\nQ\n")
            doc.xref_set_key(page.xref, "Contents", f"[{s0} 0 R {s1} 0 R]")
            doc.save(src)

        items = [[40, 40 + i * 12, 200, 52 + i * 12, f"OCR Line {i}"] for i in range(40)]
        ops = [{"action": "ocr", "page": 0, "items": items}]
        for i in range(5):
            ops.append({"action": "text", "page": 0, "x": 40, "y": 540 + i * 10, "text": f"Extra {i}", "size": 9})

        run_editor(dict(source=str(src), output=str(out), operations=ops))
        with pymupdf.open(out) as doc:
            page = doc[0]
            content_xrefs = page.get_contents()
            self.assertGreaterEqual(len(content_xrefs), 2)
            # Original stream 0 must not accumulate repeated q wrappers.
            for xref in content_xrefs:
                data = doc.xref_stream(xref)
                if b"1 0 0 1 10 10 cm" in data:
                    leading_q = len(re.findall(rb"\bq\b", data.split(b"1 0 0 1 10 10 cm")[0]))
                    self.assertLessEqual(leading_q, 2, f"Stream rewritten with {leading_q} leading q tokens")
            full_bytes = page.read_contents()
            tokens = re.findall(rb"(?:^|[\s\[\]()<>/{}%])([qQ])(?=$|[\s\[\]()<>/{}%])", full_bytes)
            depth = 0
            max_depth = 0
            for tok in tokens:
                if tok == b"q":
                    depth += 1
                    if depth > max_depth:
                        max_depth = depth
                else:
                    depth -= 1
                    self.assertGreaterEqual(depth, 0, "Unbalanced Q before q in concatenated contents")
            self.assertEqual(depth, 0, f"Unbalanced q/Q in contents: final depth={depth}")
            self.assertLessEqual(max_depth, 3, f"Excessive q/Q nesting depth={max_depth}")
            text = page.get_text()
            for i in range(40):
                self.assertIn(f"OCR Line {i}", text)
            for i in range(5):
                self.assertIn(f"Extra {i}", text)

    def test_p0_bleed_and_canvas_size_preserve_rotation_and_crop_origin(self):
        src = self.root / "rot_crop.pdf"
        bled = self.root / "rot_crop_bled.pdf"
        resized = self.root / "rot_crop_resized.pdf"
        with pymupdf.open() as doc:
            p0 = doc.new_page(width=400, height=600)
            p0.insert_text((120, 200), "CroppedText")
            p0.set_cropbox(pymupdf.Rect(50, 60, 350, 540))  # 300x480 non-origin CropBox
            p1 = doc.new_page(width=400, height=600)
            p1.insert_text((120, 200), "RotatedText")
            p1.set_rotation(90)  # displayed 600x400
            doc.save(src)

        with pymupdf.open(src) as orig:
            orig_p0_bbox = orig[0].search_for("CroppedText")[0]
            orig_p1_bbox = orig[1].search_for("RotatedText")[0]

        run_editor(dict(
            source=str(src),
            output=str(bled),
            operations=[{"action": "bleed", "pages": [0, 1], "left": 10.0, "top": 20.0, "right": 30.0, "bottom": 40.0}],
        ))
        with pymupdf.open(bled) as doc:
            # Page 0: rot=0, cropped 300x480
            self.assertAlmostEqual(doc[0].rect.width, 300.0, delta=1.0)
            self.assertAlmostEqual(doc[0].rect.height, 480.0, delta=1.0)
            self.assertAlmostEqual(doc[0].mediabox.width, 340.0, delta=1.0)
            self.assertAlmostEqual(doc[0].mediabox.height, 540.0, delta=1.0)
            self.assertAlmostEqual(doc[0].trimbox.width, 300.0, delta=1.0)
            self.assertAlmostEqual(doc[0].trimbox.height, 480.0, delta=1.0)
            hits0 = doc[0].search_for("CroppedText")
            self.assertTrue(hits0, "CroppedText missing after bleed")
            self.assertAlmostEqual(hits0[0].x0, orig_p0_bbox.x0, delta=2.0)
            self.assertAlmostEqual(hits0[0].y0, orig_p0_bbox.y0, delta=2.0)

            # Page 1: rot=90, displayed 600x400 -> unrotated width 400+20+40=460, height 600+10+30=640
            self.assertAlmostEqual(doc[1].rect.width, 600.0, delta=1.0)
            self.assertAlmostEqual(doc[1].rect.height, 400.0, delta=1.0)
            self.assertAlmostEqual(doc[1].mediabox.width, 460.0, delta=1.0)
            self.assertAlmostEqual(doc[1].mediabox.height, 640.0, delta=1.0)
            self.assertAlmostEqual(doc[1].trimbox.width, 400.0, delta=1.0)
            self.assertAlmostEqual(doc[1].trimbox.height, 600.0, delta=1.0)
            hits1 = doc[1].search_for("RotatedText")
            self.assertTrue(hits1, "RotatedText missing after bleed")
            self.assertAlmostEqual(hits1[0].x0, orig_p1_bbox.x0, delta=2.0)
            self.assertAlmostEqual(hits1[0].y0, orig_p1_bbox.y0, delta=2.0)

        run_editor(dict(
            source=str(src),
            output=str(resized),
            operations=[{"action": "canvas_size", "pages": [0, 1], "width": 500.0, "height": 700.0}],
        ))
        with pymupdf.open(resized) as doc:
            # Page 0: cropped origin preserved so CroppedText stays visible
            self.assertAlmostEqual(doc[0].rect.width, 500.0, delta=1.0)
            self.assertAlmostEqual(doc[0].rect.height, 700.0, delta=1.0)
            self.assertIn("CroppedText", doc[0].get_text())
            # Page 1: rot=90 displayed size must be 500x700 (not swapped to 700x500)
            self.assertAlmostEqual(doc[1].rect.width, 500.0, delta=1.0)
            self.assertAlmostEqual(doc[1].rect.height, 700.0, delta=1.0)

    def test_p0_xref_preserved_across_intermediate_save_and_replay(self):
        src = self.root / "xref_src.pdf"
        rev1 = self.root / "xref_rev1.pdf"
        replayed = self.root / "xref_replayed.pdf"

        pix = pymupdf.Pixmap(pymupdf.csRGB, pymupdf.IRect(0, 0, 4, 4), False)
        pix.set_rect(pix.irect, (20, 120, 220))
        png_bytes = pix.tobytes("png")

        with pymupdf.open() as doc:
            page = doc.new_page(width=400, height=500)
            a1 = page.add_text_annot((80, 80), "note A")
            a2 = page.add_text_annot((160, 160), "note B")
            w = pymupdf.Widget()
            w.field_type = pymupdf.PDF_WIDGET_TYPE_TEXT
            w.field_name = "field1"
            w.rect = pymupdf.Rect(80, 220, 220, 245)
            w.field_value = "initial"
            page.add_widget(w)
            page.insert_image(pymupdf.Rect(80, 280, 140, 340), stream=png_bytes)
            doc.save(src)

        with pymupdf.open(src) as doc:
            annots = list(doc[0].annots())
            note_a_xref = next(a.xref for a in annots if a.info.get("content") == "note A")
            note_b_xref_orig = next(a.xref for a in annots if a.info.get("content") == "note B")
            widget_xref_orig = next(w.xref for w in doc[0].widgets() if w.field_name == "field1")

        # Step A: delete note A and save intermediate revision.
        run_editor(dict(
            source=str(src),
            output=str(rev1),
            operations=[{"action": "delete_annot", "page": 0, "xref": note_a_xref}],
        ))
        with pymupdf.open(rev1) as doc:
            note_b_xref_rev1 = next(a.xref for a in doc[0].annots() if a.info.get("content") == "note B")
            widget_xref_rev1 = next(w.xref for w in doc[0].widgets() if w.field_name == "field1")
        self.assertEqual(note_b_xref_rev1, note_b_xref_orig)
        self.assertEqual(widget_xref_rev1, widget_xref_orig)

        _, obj_res = run_editor(dict(tool="inspect_objects", source=str(rev1), page=0))
        img_objs = [o for o in obj_res["objects"] if o.get("existing") and o.get("kind") == "image"]
        self.assertEqual(len(img_objs), 1)
        img_id = img_objs[0]["id"]
        new_rect = [200.0, 300.0, 260.0, 360.0]

        # Step B: replay ops from original source using xrefs/ids observed on rev1.
        run_editor(dict(
            source=str(src),
            output=str(replayed),
            operations=[
                {"action": "delete_annot", "page": 0, "xref": note_a_xref},
                {"action": "edit_note", "page": 0, "xref": note_b_xref_rev1, "text": "note B edited"},
                {"action": "set_form_field", "page": 0, "xref": widget_xref_rev1, "name": "field1", "value": "hello"},
                {"action": "move_object", "page": 0, "id": img_id, "rect": new_rect},
            ],
        ))
        with pymupdf.open(replayed) as doc:
            annots = list(doc[0].annots())
            self.assertEqual(len(annots), 1)
            self.assertEqual(annots[0].info.get("content"), "note B edited")
            widgets = list(doc[0].widgets())
            self.assertEqual(len(widgets), 1)
            self.assertEqual(widgets[0].field_value, "hello")
            info = doc[0].get_image_info()
            self.assertEqual(len(info), 1)
            bbox = info[0]["bbox"]
            self.assertAlmostEqual(bbox[0], new_rect[0], delta=2.0)
            self.assertAlmostEqual(bbox[1], new_rect[1], delta=2.0)

    def test_p0_encrypted_pdf_merge_and_pdf_to_images_with_password(self):
        enc_pdf = self.root / "enc_two.pdf"
        plain_pdf = self.root / "plain_one.pdf"
        img_dir = self.root / "enc_imgs"
        merged_pdf = self.root / "merged_enc.pdf"
        merged_map_pdf = self.root / "merged_enc_map.pdf"

        with pymupdf.open() as doc:
            doc.new_page().insert_text((72, 72), "Secret P1")
            doc.new_page().insert_text((72, 72), "Secret P2")
            doc.save(enc_pdf, encryption=pymupdf.PDF_ENCRYPT_AES_256, user_pw="open123", owner_pw="own123")
        with pymupdf.open() as doc:
            doc.new_page().insert_text((72, 72), "Plain P3")
            doc.save(plain_pdf)

        # pdf_to_images: fails without password, succeeds with password.
        rc, err = run_editor(
            dict(tool="pdf_to_images", source=str(enc_pdf), output_dir=str(img_dir), format="png", dpi=100),
            check=False,
        )
        self.assertNotEqual(rc, 0)
        self.assertIn("error", err)

        _, res_img = run_editor(
            dict(tool="pdf_to_images", source=str(enc_pdf), output_dir=str(img_dir), format="png", dpi=100, password="open123")
        )
        self.assertEqual(len(res_img["files"]), 2)
        for fp in res_img["files"]:
            self.assertTrue(Path(fp).is_file())

        # merge: fails without password, succeeds with password or passwords map.
        rc, err = run_editor(
            dict(tool="merge", files=[str(enc_pdf), str(plain_pdf)], output=str(merged_pdf)),
            check=False,
        )
        self.assertNotEqual(rc, 0)
        self.assertIn("error", err)

        _, res_m = run_editor(
            dict(tool="merge", files=[str(enc_pdf), str(plain_pdf)], output=str(merged_pdf), password="open123")
        )
        self.assertEqual(res_m["pages"], 3)
        with pymupdf.open(merged_pdf) as doc:
            texts = [p.get_text().strip() for p in doc]
        self.assertEqual(texts, ["Secret P1", "Secret P2", "Plain P3"])

        _, res_m2 = run_editor(
            dict(
                tool="merge",
                files=[str(enc_pdf), str(plain_pdf)],
                output=str(merged_map_pdf),
                passwords={str(enc_pdf): "open123"},
            )
        )
        self.assertEqual(res_m2["pages"], 3)

    def test_p0_hwpx_multiparagraph_memo_delete_child_tags_entities_and_fieldid(self):
        import xml.etree.ElementTree as ET
        import zipfile

        hwpx_path = self.root / "p0_sample.hwpx"
        out_path = self.root / "p0_edited.hwpx"
        section_xml = (
            '<?xml version="1.0" encoding="UTF-8"?>'
            '<hs:sec xmlns:hs="http://www.hancom.co.kr/hwpml/2011/section" '
            'xmlns:hp="http://www.hancom.co.kr/hwpml/2011/paragraph">'
            '<hp:p><hp:run><hp:t>앞부분<hp:tab/>뒷부분 &#160; &#x2022; &amp;lt;</hp:t>'
            '<hp:ctrl><hp:fieldBegin id="100000" type="MEMO" name="" editable="1" dirty="0" zorder="-1" fieldid="100000" metaTag="">'
            '<hp:parameters cnt="2" name="">'
            '<hp:integerParam name="Number">1</hp:integerParam>'
            '<hp:stringParam name="Author">테스터</hp:stringParam>'
            '</hp:parameters>'
            '<hp:subList id=""><hp:p paraPrIDRef="3"><hp:run charPrIDRef="5"><hp:t>첫째줄</hp:t></hp:run></hp:p>'
            '<hp:p><hp:run><hp:t>둘째줄</hp:t></hp:run></hp:p></hp:subList>'
            '</hp:fieldBegin></hp:ctrl>'
            '<hp:ctrl><hp:fieldEnd beginIDRef="100000" fieldid="100000"/></hp:ctrl>'
            '<hp:ctrl><hp:fieldBegin id="100001" type="MEMO" name="" editable="1" dirty="0" zorder="-1" fieldid="100001" metaTag="">'
            '<hp:parameters cnt="2" name="">'
            '<hp:integerParam name="Number">2</hp:integerParam>'
            '<hp:stringParam name="Author">테스터</hp:stringParam>'
            '</hp:parameters>'
            '<hp:subList id=""><hp:p><hp:run><hp:t>삭제할 메모</hp:t></hp:run></hp:p></hp:subList>'
            '</hp:fieldBegin></hp:ctrl>'
            '<hp:ctrl><hp:fieldEnd beginIDRef="100001" fieldid="100001"/></hp:ctrl>'
            '</hp:run></hp:p>'
            '</hs:sec>'
        ).encode("utf-8")
        with zipfile.ZipFile(hwpx_path, "w") as zf:
            zf.writestr("mimetype", "application/hwp+zip", compress_type=zipfile.ZIP_STORED)
            zf.writestr("Contents/section0.xml", section_xml, compress_type=zipfile.ZIP_DEFLATED)

        _, insp = run_editor(dict(tool="hwpx_inspect", source=str(hwpx_path)))
        joined_runs = " | ".join(r["text"] for r in insp["runs"])
        self.assertNotIn("<hp:tab/>", joined_runs)
        self.assertIn("\u00a0", joined_runs)
        self.assertIn("\u2022", joined_runs)
        self.assertIn("&lt;", joined_runs)
        self.assertEqual(len(insp["memos"]), 2)
        self.assertEqual(insp["memos"][0]["text"], "첫째줄\n둘째줄")

        run_editor(dict(
            tool="hwpx_save",
            source=str(hwpx_path),
            output=str(out_path),
            text_edits=[{"index": 0, "text": "앞부분수정"}],
            memo_edits=[{"index": 0, "text": "수정1\n수정2"}],
            memo_deletes=[1],
            memo_adds=[{"run_index": 0, "author": "편집자", "text": "새 메모\n둘째줄"}],
        ))

        with zipfile.ZipFile(out_path, "r") as zf:
            raw_xml = zf.read("Contents/section0.xml").decode("utf-8")
        root = ET.fromstring(raw_xml)
        ns = {"hp": "http://www.hancom.co.kr/hwpml/2011/paragraph"}
        self.assertIsNotNone(root.find(".//hp:tab", ns), "Child tag <hp:tab/> was lost or escaped")
        self.assertNotIn("&amp;#160;", raw_xml)
        self.assertIsNone(
            root.find('.//hp:fieldEnd[@beginIDRef="100001"]', ns),
            "Orphan fieldEnd left after deleting memo 1",
        )
        field_ids = [int(el.attrib["fieldid"]) for el in root.findall(".//hp:fieldBegin", ns)]
        self.assertEqual(len(field_ids), len(set(field_ids)), f"Duplicate fieldid values: {field_ids}")
        self.assertTrue(any(fid > 100001 for fid in field_ids), f"Expected new memo fieldid > 100001, got {field_ids}")

        _, reinsp = run_editor(dict(tool="hwpx_inspect", source=str(out_path)))
        self.assertEqual(len(reinsp["memos"]), 2)
        self.assertEqual(reinsp["memos"][0]["text"], "수정1\n수정2")
        self.assertEqual(reinsp["memos"][1]["text"], "새 메모\n둘째줄")

    def test_p0_user_password_pdf_editable_and_inspectable_with_password(self):
        enc_edit = self.root / "enc_editable.pdf"
        enc_ro = self.root / "enc_readonly.pdf"
        out_edit = self.root / "enc_editable_out.pdf"
        out_ro = self.root / "enc_readonly_out.pdf"

        pix = pymupdf.Pixmap(pymupdf.csRGB, pymupdf.IRect(0, 0, 4, 4), False)
        pix.set_rect(pix.irect, (200, 40, 40))
        png_bytes = pix.tobytes("png")

        with pymupdf.open() as doc:
            p = doc.new_page(width=400, height=500)
            p.insert_text((40, 80), "Encrypted Editable")
            w = pymupdf.Widget()
            w.field_type = pymupdf.PDF_WIDGET_TYPE_TEXT
            w.field_name = "f1"
            w.rect = pymupdf.Rect(40, 120, 200, 145)
            w.field_value = "val"
            p.add_widget(w)
            p.insert_image(pymupdf.Rect(40, 180, 100, 240), stream=png_bytes)
            perms = (
                pymupdf.PDF_PERM_PRINT
                | pymupdf.PDF_PERM_MODIFY
                | pymupdf.PDF_PERM_COPY
                | pymupdf.PDF_PERM_ANNOTATE
                | pymupdf.PDF_PERM_FORM
            )
            doc.save(
                enc_edit,
                encryption=pymupdf.PDF_ENCRYPT_AES_256,
                user_pw="open123",
                owner_pw="own123",
                permissions=perms,
            )

        with pymupdf.open() as doc:
            p = doc.new_page(width=400, height=500)
            p.insert_text((40, 80), "Encrypted ReadOnly")
            doc.save(
                enc_ro,
                encryption=pymupdf.PDF_ENCRYPT_AES_256,
                user_pw="open123",
                owner_pw="own123",
                permissions=pymupdf.PDF_PERM_PRINT,
            )

        _, widgets = run_editor(dict(tool="inspect_widgets", source=str(enc_edit), password="open123"))
        self.assertFalse(widgets.get("encrypted", True), widgets)
        self.assertEqual([w["name"] for w in widgets.get("widgets", [])], ["f1"])

        _, objs = run_editor(dict(tool="inspect_objects", source=str(enc_edit), page=0, password="open123"))
        self.assertFalse(objs.get("encrypted", True), objs)
        self.assertTrue(any(o.get("existing") and o.get("kind") == "image" for o in objs.get("objects", [])))

        _, pdfa = run_editor(dict(tool="inspect_pdfa", source=str(enc_edit), password="open123"))
        self.assertFalse(pdfa.get("encrypted", True), pdfa)

        run_editor(dict(
            source=str(enc_edit),
            output=str(out_edit),
            password="open123",
            operations=[{"action": "text", "page": 0, "x": 40, "y": 300, "text": "UnlockedEdit", "size": 12}],
        ))
        with pymupdf.open(out_edit) as doc:
            if doc.needs_pass:
                self.assertTrue(doc.authenticate("open123"))
            self.assertIn("UnlockedEdit", doc[0].get_text())

        # Without password: must fail.
        rc, err = run_editor(
            dict(
                source=str(enc_edit),
                output=str(self.root / "enc_no_pw_out.pdf"),
                operations=[{"action": "text", "page": 0, "x": 40, "y": 300, "text": "Nope", "size": 12}],
            ),
            check=False,
        )
        self.assertNotEqual(rc, 0)
        self.assertIn("error", err)

        # Read-only encrypted PDF with user password: must still reject editing.
        rc, err = run_editor(
            dict(
                source=str(enc_ro),
                output=str(out_ro),
                password="open123",
                operations=[{"action": "text", "page": 0, "x": 40, "y": 300, "text": "Nope", "size": 12}],
            ),
            check=False,
        )
        self.assertNotEqual(rc, 0)
        self.assertIn("error", err)

    def test_p1_inline_replace_preserves_enlarged_size_vertical_text_and_span_color(self):
        src = self.root / "p1_inline_src.pdf"
        out_enlarged = self.root / "p1_inline_enlarged.pdf"
        out_vert = self.root / "p1_inline_vert.pdf"
        out_color = self.root / "p1_inline_color.pdf"

        with pymupdf.open() as doc:
            p = doc.new_page(width=400, height=500)
            p.insert_text((40, 80), "RedLabel", fontsize=10, color=(0.85, 0.1, 0.1))
            p.insert_text((40, 140), "SmallText", fontsize=10, color=(0.0, 0.0, 0.0))
            p.insert_text((40, 220), "A", fontsize=12, color=(0.0, 0.0, 0.0))
            doc.save(src)

        _, insp = run_editor(dict(tool="inspect_spans", source=str(src), page=0))
        spans = insp["spans"]
        red_idx = next(i for i, s in enumerate(spans) if "RedLabel" in s["text"])
        small_idx = next(i for i, s in enumerate(spans) if "SmallText" in s["text"])
        narrow_idx = next(i for i, s in enumerate(spans) if s["text"].strip() == "A")

        self.assertIn("color", spans[red_idx], spans[red_idx])
        r, g, b = spans[red_idx]["color"]
        self.assertGreater(r, 0.7)
        self.assertLess(g, 0.25)
        self.assertLess(b, 0.25)

        # Explicit enlarged size (24pt on 10pt span) must NOT be crushed back down to ~10pt.
        run_editor(dict(
            source=str(src),
            output=str(out_enlarged),
            operations=[dict(
                action="replace",
                page=0,
                index=small_idx,
                original=spans[small_idx]["text"],
                text="SmallText",
                size=24.0,
            )],
        ))
        _, insp_enlarged = run_editor(dict(tool="inspect_spans", source=str(out_enlarged), page=0))
        enlarged_span = next(s for s in insp_enlarged["spans"] if "SmallText" in s["text"])
        self.assertGreaterEqual(enlarged_span["size"], 20.0, enlarged_span)

        # Narrow single-char span replaced with longer text without enlarged size must NOT collapse to 4pt.
        run_editor(dict(
            source=str(src),
            output=str(out_vert),
            operations=[dict(
                action="replace",
                page=0,
                index=narrow_idx,
                original=spans[narrow_idx]["text"],
                text="ABCDEFGH",
            )],
        ))
        _, insp_vert = run_editor(dict(tool="inspect_spans", source=str(out_vert), page=0))
        vert_span = next(s for s in insp_vert["spans"] if "ABCDEFGH" in s["text"])
        self.assertGreaterEqual(vert_span["size"], 8.0, vert_span)

        # Replace without explicit color on red span must preserve red color.
        run_editor(dict(
            source=str(src),
            output=str(out_color),
            operations=[dict(
                action="replace",
                page=0,
                index=red_idx,
                original=spans[red_idx]["text"],
                text="RedEdit",
            )],
        ))
        _, insp_color = run_editor(dict(tool="inspect_spans", source=str(out_color), page=0))
        red_after = next(s for s in insp_color["spans"] if "RedEdit" in s["text"])
        self.assertGreater(red_after["color"][0], 0.7, red_after)
        self.assertLess(red_after["color"][1], 0.25, red_after)

    def test_p1_batch_op_duplicate_pages_unsorted_and_acroform_cjk_da_and_multiselect(self):
        src3 = self.root / "p1_3pages.pdf"
        out_batch = self.root / "p1_batch.pdf"
        out_dup = self.root / "p1_dup_unsorted.pdf"
        with pymupdf.open() as doc:
            for lbl in ("P0", "P1", "P2"):
                doc.new_page(width=400, height=500).insert_text((40, 80), lbl)
            doc.save(src3)

        # Batch action applying multiple OCR ops in one operation.
        run_editor(dict(
            source=str(src3),
            output=str(out_batch),
            operations=[dict(
                action="batch",
                operations=[
                    dict(action="ocr", page=0, items=[[40, 120, 120, 140, "OCR0"]]),
                    dict(action="ocr", page=1, items=[[40, 120, 120, 140, "OCR1"]]),
                ],
            )],
        ))
        with pymupdf.open(out_batch) as doc:
            self.assertIn("OCR0", doc[0].get_text())
            self.assertIn("OCR1", doc[1].get_text())

        # Unsorted duplicate_pages [2, 0] must duplicate both page 0 and page 2.
        _, dup_res = run_editor(dict(
            source=str(src3),
            output=str(out_dup),
            operations=[dict(action="duplicate_pages", pages=[2, 0])],
        ))
        self.assertEqual(dup_res.get("pages"), 5, dup_res)
        with pymupdf.open(out_dup) as doc:
            self.assertEqual([p.get_text().strip() for p in doc], ["P0", "P0", "P1", "P2", "P2"])

        # AcroForm CJK DA preservation when color operator precedes Tf.
        form_src = self.root / "p1_form_da.pdf"
        form_out = self.root / "p1_form_da_out.pdf"
        with pymupdf.open() as doc:
            p = doc.new_page(width=400, height=500)
            w = pymupdf.Widget()
            w.field_type = pymupdf.PDF_WIDGET_TYPE_TEXT
            w.field_name = "kor_blue"
            w.rect = pymupdf.Rect(40, 60, 240, 90)
            w.text_color = (0, 0, 1)
            w.text_fontsize = 12
            p.add_widget(w)
            w_xref = w.xref
            doc.xref_set_key(w_xref, "DA", "(0 0 1 rg /Helv 12 Tf)")
            # Also add a multiselect listbox.
            lb = pymupdf.Widget()
            lb.field_type = pymupdf.PDF_WIDGET_TYPE_LISTBOX
            lb.field_name = "multi_list"
            lb.choice_values = ["A", "B", "C"]
            lb.field_flags = pymupdf.PDF_CH_FIELD_IS_MULTI_SELECT
            lb.rect = pymupdf.Rect(40, 120, 180, 210)
            p.add_widget(lb)
            lb_xref = lb.xref
            doc.save(form_src)

        run_editor(dict(
            source=str(form_src),
            output=str(form_out),
            operations=[
                dict(action="set_form_field", page=0, xref=w_xref, name="kor_blue", value="한글테스트"),
                dict(action="set_form_field", page=0, xref=lb_xref, name="multi_list", values=["A", "C"]),
            ],
        ))
        with pymupdf.open(form_out) as doc:
            da_val = doc.xref_get_key(w_xref, "DA")[1]
            self.assertIn("/LflKor", da_val, da_val)
            self.assertIn("0 0 1 rg", da_val, da_val)

        # inspect_pdfa returns edit_restriction key.
        ro_pdf = self.root / "p1_ro.pdf"
        with pymupdf.open(src3) as doc:
            doc.save(ro_pdf, encryption=pymupdf.PDF_ENCRYPT_AES_256,
                     user_pw="", owner_pw="own", permissions=pymupdf.PDF_PERM_PRINT)
        _, info_ok = run_editor(dict(tool="inspect_pdfa", source=str(src3)))
        self.assertIn("edit_restriction", info_ok, info_ok)
        self.assertEqual(info_ok["edit_restriction"], "")
        _, info_ro = run_editor(dict(tool="inspect_pdfa", source=str(ro_pdf)))
        self.assertIn("edit_restriction", info_ro, info_ro)
        self.assertTrue(bool(info_ro["edit_restriction"]), info_ro)

    def test_replace_image_object_placed_and_existing_pdf_image(self):
        import base64
        import io
        from PIL import Image

        def png_b64(rgb):
            buf = io.BytesIO()
            Image.new("RGB", (32, 32), rgb).save(buf, format="PNG")
            return base64.b64encode(buf.getvalue()).decode("ascii")

        def mean_rgb_at(pdf_path, rect):
            with pymupdf.open(pdf_path) as d:
                clip = pymupdf.Rect(*rect)
                pix = d[0].get_pixmap(clip=clip, dpi=72, alpha=False)
                raw = pix.samples
                n = len(raw) // 3
                return (
                    sum(raw[i] for i in range(0, len(raw), 3)) / n,
                    sum(raw[i + 1] for i in range(0, len(raw), 3)) / n,
                    sum(raw[i + 2] for i in range(0, len(raw), 3)) / n,
                )

        src = self.root / "replace_img_src.pdf"
        out_replaced = self.root / "replace_img_out.pdf"
        out_resized = self.root / "replace_img_resized.pdf"
        out_undo = self.root / "replace_img_undo.pdf"
        red_bytes = base64.b64decode(png_b64((230, 30, 30)))
        with pymupdf.open() as doc:
            p = doc.new_page(width=400, height=500)
            p.insert_image(pymupdf.Rect(40, 40, 140, 140), stream=red_bytes)
            doc.save(src)

        _, insp0 = run_editor(dict(tool="inspect_objects", source=str(src), page=0))
        existing_imgs = [o for o in insp0.get("objects", []) if o.get("existing") and o.get("kind") == "image"]
        self.assertEqual(len(existing_imgs), 1, insp0)
        ex_id = existing_imgs[0]["id"]

        ops = [
            # Add a placed blue image object.
            dict(action="add_image_object", page=0, id="img-placed-1",
                 rect=[200, 40, 300, 140], image_base64=png_b64((20, 80, 235))),
            # Replace existing red PDF image -> green.
            dict(action="replace_image_object", page=0, id=ex_id,
                 image_base64=png_b64((25, 200, 50))),
            # Replace placed blue image -> yellow.
            dict(action="replace_image_object", page=0, id="img-placed-1",
                 image_base64=png_b64((240, 220, 20))),
        ]
        run_editor(dict(source=str(src), output=str(out_replaced), operations=ops))

        g_r, g_g, g_b = mean_rgb_at(out_replaced, (55, 55, 125, 125))
        self.assertGreater(g_g, 160, (g_r, g_g, g_b))
        self.assertLess(g_r, 80, (g_r, g_g, g_b))

        y_r, y_g, y_b = mean_rgb_at(out_replaced, (215, 55, 285, 125))
        self.assertGreater(y_r, 190, (y_r, y_g, y_b))
        self.assertGreater(y_g, 170, (y_r, y_g, y_b))
        self.assertLess(y_b, 80, (y_r, y_g, y_b))

        # Subsequent inspect_objects & 8-handle move_object resize on replaced existing image.
        _, insp1 = run_editor(dict(tool="inspect_objects", source=str(out_replaced), page=0))
        ex_after = [o for o in insp1.get("objects", []) if o.get("id") == ex_id]
        self.assertEqual(len(ex_after), 1, insp1)
        run_editor(dict(
            source=str(out_replaced),
            output=str(out_resized),
            operations=[dict(action="move_object", page=0, id=ex_id, rect=[40, 40, 180, 180])],
        ))
        rs_r, rs_g, rs_b = mean_rgb_at(out_resized, (150, 150, 170, 170))
        self.assertGreater(rs_g, 160, (rs_r, rs_g, rs_b))
        self.assertLess(rs_r, 80, (rs_r, rs_g, rs_b))

        # Undo replay (prefix without replace ops) restores original red pixels.
        run_editor(dict(source=str(src), output=str(out_undo), operations=ops[:1]))
        orig_r, orig_g, orig_b = mean_rgb_at(out_undo, (55, 55, 125, 125))
        self.assertGreater(orig_r, 180, (orig_r, orig_g, orig_b))
        self.assertLess(orig_g, 80, (orig_r, orig_g, orig_b))

    def test_permanent_redaction_removes_text_and_image_pixels(self):
        import io
        from PIL import Image

        src = self.root / "redact_src.pdf"
        out = self.root / "redact_out.pdf"
        blue_buf = io.BytesIO()
        Image.new("RGB", (64, 64), (20, 90, 240)).save(blue_buf, format="PNG")
        with pymupdf.open() as doc:
            p = doc.new_page(width=420, height=520)
            p.insert_text((40, 80), "SECRET-12345", fontsize=16)
            # Korean text using built-in MuPDF CJK font.
            p.insert_text((40, 110), "주민번호", fontname="korea", fontsize=16)
            p.insert_text((40, 220), "KEEP-ME-VISIBLE", fontsize=14)
            p.insert_image(pymupdf.Rect(40, 260, 200, 380), stream=blue_buf.getvalue())
            doc.save(src)

        orig_bytes = src.read_bytes()
        run_editor(dict(
            source=str(src),
            output=str(out),
            operations=[
                dict(action="redact_rect", page=0, rect=[30, 58, 220, 130]),
                dict(action="redact_rect", page=0, rect=[60, 280, 140, 350]),
            ],
        ))
        # Original file must remain untouched (atomic separate output).
        self.assertEqual(src.read_bytes(), orig_bytes)

        with pymupdf.open(out) as doc:
            txt = doc[0].get_text()
            self.assertNotIn("SECRET-12345", txt, txt)
            self.assertNotIn("주민번호", txt, txt)
            self.assertEqual(doc[0].search_for("SECRET-12345"), [])
            self.assertEqual(doc[0].search_for("주민번호"), [])
            self.assertIn("KEEP-ME-VISIBLE", txt, txt)

            # Pixels inside redacted box are black.
            pix_in = doc[0].get_pixmap(clip=pymupdf.Rect(75, 295, 125, 335), dpi=72, alpha=False)
            raw_in = pix_in.samples
            n_in = len(raw_in) // 3
            mean_in = sum(raw_in[i] + raw_in[i + 1] + raw_in[i + 2] for i in range(0, len(raw_in), 3)) / (3 * n_in)
            self.assertLess(mean_in, 15.0, f"Redacted region not black: {mean_in}")

            # Unredacted portion of the blue image outside the redaction box stays blue.
            # (64x64 image keeps 1:1 aspect ratio inside [40,260,200,380], occupying x=[60,180].)
            pix_out = doc[0].get_pixmap(clip=pymupdf.Rect(150, 295, 175, 335), dpi=72, alpha=False)
            raw_out = pix_out.samples
            n_out = len(raw_out) // 3
            mean_b = sum(raw_out[i + 2] for i in range(0, len(raw_out), 3)) / n_out
            mean_r = sum(raw_out[i] for i in range(0, len(raw_out), 3)) / n_out
            self.assertGreater(mean_b, 180.0, (mean_r, mean_b))
            self.assertLess(mean_r, 80.0, (mean_r, mean_b))

    def test_markup_annotations_accept_one_step_contents(self):
        src = self.root / "markup_note_src.pdf"
        out = self.root / "markup_note_out.pdf"
        with pymupdf.open() as doc:
            p = doc.new_page(width=400, height=500)
            p.insert_text((40, 80), "HighlightMe", fontsize=14)
            p.insert_text((40, 120), "UnderlineMe", fontsize=14)
            p.insert_text((40, 160), "StrikeoutMe", fontsize=14)
            doc.save(src)

        run_editor(dict(
            source=str(src),
            output=str(out),
            operations=[
                dict(action="highlight", page=0, rects=[[40, 65, 140, 85]], contents="하이라이트 메모"),
                dict(action="underline", page=0, rects=[[40, 105, 140, 125]], contents="밑줄 메모"),
                dict(action="strikeout", page=0, rects=[[40, 145, 140, 165]], contents="취소선 메모"),
            ],
        ))
        with pymupdf.open(out) as doc:
            contents = {a.type[1]: a.info.get("content", "") for a in doc[0].annots()}
            self.assertEqual(len(contents), 3)
            self.assertEqual(contents.get("Highlight"), "하이라이트 메모")
            self.assertEqual(contents.get("Underline"), "밑줄 메모")
            self.assertEqual(contents.get("StrikeOut"), "취소선 메모")

    def test_shape_and_ink_annots_exposed_rendered_and_editable(self):
        import ctypes
        import os

        bridge_dll = Path(__file__).resolve().parents[1] / "native" / "bin" / "leaflet_mupdf_path.dll"
        if not bridge_dll.is_file():
            if os.environ.get("LEAFLET_STRICT_NATIVE_TESTS") == "1":
                raise AssertionError("leaflet_mupdf_path.dll not built (required under --strict-native)")
            self.skipTest("leaflet_mupdf_path.dll not built")

        src = self.root / "ink_src.pdf"
        out = self.root / "ink_out.pdf"
        out_edited = self.root / "ink_edited.pdf"
        out_deleted = self.root / "ink_deleted.pdf"
        with pymupdf.open() as doc:
            p = doc.new_page(width=400, height=400)
            p.insert_text((40, 40), "Ink Test", fontsize=12)
            doc.save(src)

        run_editor(dict(
            source=str(src),
            output=str(out),
            preserve_xrefs=True,
            operations=[
                dict(action="annot_ink", page=0, strokes=[[[60, 100], [120, 150], [200, 120], [260, 220]]], contents="초기 필기"),
                dict(action="annot_rect", page=0, rect=[60, 250, 180, 320], contents="사각형 설명"),
                dict(action="annot_arrow", page=0, x0=220, y0=260, x1=340, y1=330, contents="화살표 설명"),
            ],
        ))

        mupdf_dir = str(Path(pymupdf.__file__).parent)
        os.add_dll_directory(mupdf_dir)
        lib = ctypes.WinDLL(str(bridge_dll))
        lib.leaflet_pdf_page_annots.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.POINTER(ctypes.c_void_p)]
        lib.leaflet_pdf_page_annots.restype = ctypes.c_int
        lib.leaflet_pdf_render_bgra.argtypes = [
            ctypes.c_char_p, ctypes.c_int, ctypes.c_float, ctypes.c_int,
            ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_void_p),
        ]
        lib.leaflet_pdf_render_bgra.restype = ctypes.c_int
        lib.leaflet_pdf_free.argtypes = [ctypes.c_void_p]

        ptr = ctypes.c_void_p()
        self.assertEqual(lib.leaflet_pdf_page_annots(str(out).encode("utf-8"), 0, ctypes.byref(ptr)), 1)
        try:
            annots = json.loads(ctypes.string_at(ptr.value).decode("utf-8"))
        finally:
            if ptr.value:
                lib.leaflet_pdf_free(ptr)

        by_type = {a["type"]: a for a in annots}
        self.assertEqual(set(by_type.keys()), {"ink", "square", "line"}, annots)
        self.assertEqual(by_type["ink"]["contents"], "초기 필기")
        self.assertEqual(by_type["square"]["contents"], "사각형 설명")
        self.assertEqual(by_type["line"]["contents"], "화살표 설명")

        # Verify non-white pixels rendered inside the ink region via DLL BGRA renderer.
        w, h, stride = ctypes.c_int(), ctypes.c_int(), ctypes.c_int()
        buf = ctypes.c_void_p()
        self.assertEqual(
            lib.leaflet_pdf_render_bgra(
                str(out).encode("utf-8"), 0, ctypes.c_float(1.0), 1024,
                ctypes.byref(w), ctypes.byref(h), ctypes.byref(stride), ctypes.byref(buf),
            ),
            1,
        )
        try:
            raw = ctypes.string_at(buf.value, stride.value * h.value)
        finally:
            if buf.value:
                lib.leaflet_pdf_free(buf)
        nonwhite = 0
        for y in range(90, 230):
            for x in range(50, 270):
                off = y * stride.value + x * 4
                if raw[off] < 245 or raw[off + 1] < 245 or raw[off + 2] < 245:
                    nonwhite += 1
        self.assertGreater(nonwhite, 200)

        # Edit ink comment and then delete ink annotation by xref.
        ink_xref = by_type["ink"]["xref"]
        run_editor(dict(
            source=str(out),
            output=str(out_edited),
            preserve_xrefs=True,
            operations=[dict(action="edit_note", page=0, xref=ink_xref, text="수정된 필기")],
        ))
        with pymupdf.open(out_edited) as doc:
            ink = next(a for a in doc[0].annots() if a.type[1] == "Ink")
            self.assertEqual(ink.info.get("content"), "수정된 필기")

        run_editor(dict(
            source=str(out_edited),
            output=str(out_deleted),
            preserve_xrefs=True,
            operations=[dict(action="delete_annot", page=0, xref=ink_xref)],
        ))
        with pymupdf.open(out_deleted) as doc:
            types = {a.type[1] for a in doc[0].annots()}
            self.assertEqual(types, {"Square", "Line"})

        # Delete arrow using stale xref + annot_type/rect fallback.
        out_fallback = self.root / "ink_fallback_deleted.pdf"
        line_rect = by_type["line"]["rect"]
        run_editor(dict(
            source=str(out_deleted),
            output=str(out_fallback),
            preserve_xrefs=True,
            operations=[dict(
                action="delete_annot",
                page=0,
                xref=99999,
                annot_type="line",
                rect=line_rect,
            )],
        ))
        with pymupdf.open(out_fallback) as doc:
            types = {a.type[1] for a in doc[0].annots()}
            self.assertEqual(types, {"Square"})

        # Deleting a non-existent annotation must fail explicitly instead of silently succeeding.
        rc, reply = run_editor(dict(
            source=str(out_fallback),
            output=str(self.root / "ink_missing.pdf"),
            preserve_xrefs=True,
            operations=[dict(action="delete_annot", page=0, xref=99999, annot_type="line", rect=[0, 0, 10, 10])],
        ), check=False)
        self.assertNotEqual(rc, 0)
        self.assertIn("error", reply)

    def test_overlapping_notes_use_pdf_nm_and_edit_note_fails_when_missing(self):
        import ctypes
        import os

        bridge_dll = Path(__file__).resolve().parents[1] / "native" / "bin" / "leaflet_mupdf_path.dll"
        if not bridge_dll.is_file():
            if os.environ.get("LEAFLET_STRICT_NATIVE_TESTS") == "1":
                raise AssertionError("leaflet_mupdf_path.dll not built (required under --strict-native)")
            self.skipTest("leaflet_mupdf_path.dll not built")

        src = self.root / "nm_src.pdf"
        created = self.root / "nm_created.pdf"
        edited = self.root / "nm_edited.pdf"
        deleted = self.root / "nm_deleted.pdf"
        with pymupdf.open() as doc:
            doc.new_page(width=400, height=400).insert_text((40, 40), "NM Test", fontsize=12)
            doc.save(src)

        run_editor(dict(
            source=str(src),
            output=str(created),
            preserve_xrefs=True,
            operations=[
                dict(action="note", page=0, x=100, y=100, text="First Note"),
                dict(action="note", page=0, x=100, y=100, text="Second Note"),
            ],
        ))

        mupdf_dir = str(Path(pymupdf.__file__).parent)
        os.add_dll_directory(mupdf_dir)
        lib = ctypes.PyDLL(str(bridge_dll))
        lib.leaflet_pdf_page_annots.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.POINTER(ctypes.c_void_p)]
        lib.leaflet_pdf_page_annots.restype = ctypes.c_int
        lib.leaflet_pdf_free.argtypes = [ctypes.c_void_p]

        def read_annots(path):
            ptr = ctypes.c_void_p()
            self.assertEqual(lib.leaflet_pdf_page_annots(str(path).encode("utf-8"), 0, ctypes.byref(ptr)), 1)
            try:
                return json.loads(ctypes.string_at(ptr.value).decode("utf-8"))
            finally:
                if ptr.value:
                    lib.leaflet_pdf_free(ptr)

        annots = read_annots(created)
        self.assertEqual(len(annots), 2)
        first = next(a for a in annots if a["contents"] == "First Note")
        second = next(a for a in annots if a["contents"] == "Second Note")
        self.assertTrue(first["nm"])
        self.assertTrue(second["nm"])
        self.assertNotEqual(first["nm"], second["nm"])

        # Edit ONLY the second overlapping note using a stale xref and its exact /NM identity.
        run_editor(dict(
            source=str(created),
            output=str(edited),
            preserve_xrefs=True,
            operations=[dict(action="edit_note", page=0, xref=999999, nm=second["nm"], text="Second Edited")],
        ))
        after_edit = {a["nm"]: a["contents"] for a in read_annots(edited)}
        self.assertEqual(after_edit[first["nm"]], "First Note")
        self.assertEqual(after_edit[second["nm"]], "Second Edited")

        # Delete ONLY the second overlapping note by /NM even with stale xref.
        run_editor(dict(
            source=str(edited),
            output=str(deleted),
            preserve_xrefs=True,
            operations=[dict(action="delete_annot", page=0, xref=999999, nm=second["nm"])],
        ))
        remaining = read_annots(deleted)
        self.assertEqual(len(remaining), 1)
        self.assertEqual(remaining[0]["nm"], first["nm"])
        self.assertEqual(remaining[0]["contents"], "First Note")

        # Editing a nonexistent annotation must fail explicitly instead of silently succeeding.
        rc, reply = run_editor(dict(
            source=str(deleted),
            output=str(self.root / "nm_missing.pdf"),
            preserve_xrefs=True,
            operations=[dict(action="edit_note", page=0, xref=999999, nm="does-not-exist", text="Nope")],
        ), check=False)
        self.assertNotEqual(rc, 0)
        self.assertIn("error", reply)
