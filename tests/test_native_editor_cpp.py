"""Parity tests for the native C++/Qt 6 leaflet-editor.exe worker."""
import base64
import json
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


@unittest.skipUnless(EDITOR_EXE.is_file(), "leaflet-editor.exe not built")
class NativeEditorCppTests(unittest.TestCase):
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
