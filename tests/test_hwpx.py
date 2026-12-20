import io
import os
from pathlib import Path
import tempfile
import unittest
from zipfile import ZipFile

from pdfeditor.filetypes import is_hwp, is_hancom_document
from pdfeditor.hwpx import HwpDocument, HwpxDocument, embedded_preview


SECTION = b"""<?xml version="1.0" encoding="UTF-8"?>
<hs:sec xmlns:hs="http://www.hancom.co.kr/hwpml/2011/section"
        xmlns:hp="http://www.hancom.co.kr/hwpml/2011/paragraph">
  <hp:p><hp:run charPrIDRef="7"><hp:t>Name &amp; date</hp:t></hp:run></hp:p>
  <hp:p><hp:run><hp:t>Unit<hp:tab/>value</hp:t>
    <hp:tbl><hp:tr><hp:tc><hp:subList><hp:p><hp:run charPrIDRef="9">
      <hp:t/>
    </hp:run></hp:p></hp:subList></hp:tc></hp:tr></hp:tbl>
  </hp:run></hp:p>
</hs:sec>"""

MEMO_FIELD = """<hp:ctrl><hp:fieldBegin id="17" type="MEMO" fieldid="31">
    <hp:parameters><hp:stringParam name="Author">검토자 &amp; A</hp:stringParam></hp:parameters>
    <hp:subList><hp:p><hp:run><hp:t>첫째 줄<hp:lineBreak/>둘째<hp:tab/>줄</hp:t></hp:run></hp:p>
    <hp:p><hp:run><hp:t>다음 문단</hp:t></hp:run></hp:p></hp:subList>
  </hp:fieldBegin></hp:ctrl>""".encode("utf-8")


def section_with_memos():
    legacy_memo = MEMO_FIELD.replace(b' type="MEMO"', b'').replace(
        b'name="Author">' + '검토자 &amp; A'.encode(),
        b'name="Command">MEMO/65535/2/1/2/Legacy/;')
    other_field = MEMO_FIELD.replace(b'type="MEMO"', b'type="CROSSREF"')
    return SECTION.replace(b'<hp:t>Name', MEMO_FIELD + legacy_memo + other_field + b'<hp:t>Name')


class HwpxTests(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.addCleanup(self.folder.cleanup)
        self.path = Path(self.folder.name) / "sample.hwpx"

    def write_package(self, signed=False, section=SECTION):
        with ZipFile(self.path, "w") as archive:
            archive.writestr("mimetype", b"application/hwp+zip")
            archive.writestr("Contents/section0.xml", section)
            archive.writestr("BinData/image.png", b"unchanged resource")
            if signed:
                archive.writestr("META-INF/signatures.xml", b"<signatures/>")

    def test_save_preserves_xml_and_resources_outside_changed_runs(self):
        self.write_package()
        document = HwpxDocument(self.path)
        self.assertEqual([(field.text, field.cell) for field in document.fields],
                         [("Name & date", False), ("", True)])
        saved = document.save({0: "홍길동 <A>", 1: "2026 & 2027"})
        self.assertEqual([field.text for field in saved.fields], ["홍길동 <A>", "2026 & 2027"])
        with ZipFile(self.path) as archive:
            expected = SECTION.replace(b"Name &amp; date", "홍길동 &lt;A&gt;".encode())
            expected = expected.replace(b"<hp:t/>", b"<hp:t>2026 &amp; 2027</hp:t>")
            self.assertEqual(archive.read("Contents/section0.xml"), expected)
            self.assertEqual(archive.read("BinData/image.png"), b"unchanged resource")
        self.assertEqual(saved.save({1: ""}).fields[1].text, "")

    def test_save_preserves_an_external_replacement(self):
        self.write_package()
        document = HwpxDocument(self.path)
        replacement = self.path.with_name("new.hwpx")
        replacement.write_bytes(b"external contents")
        os.replace(replacement, self.path)
        with self.assertRaises(ValueError):
            document.save({0: "edit"})
        self.assertEqual(self.path.read_bytes(), b"external contents")

    def test_reads_inline_and_legacy_memos_and_preserves_them_when_saving(self):
        self.write_package(section=section_with_memos())
        document = HwpxDocument(self.path)
        self.assertEqual([memo.author for memo in document.memos], ["검토자 & A", "Legacy"])
        self.assertEqual([memo.text for memo in document.memos],
                         ["첫째 줄\n둘째\t줄\n다음 문단"] * 2)
        self.assertEqual([field.text for field in document.fields], ["Name & date", ""])
        saved = document.save({0: "Edited body text"})
        self.assertEqual(saved.memos, document.memos)

    def test_add_and_edit_memos_in_one_save_and_replay_undo(self):
        self.write_package(section=section_with_memos())
        document = HwpxDocument(self.path)
        base = document.snapshot(self.path.with_name("baseline.hwpx"))
        anchor = base.memo_anchor("d a t e", {})
        new = base.new_memo(anchor, "새 메모 <A>\n확인\t완료", "Leaflet", [])
        saved = base.save({0: "Full name & date tomorrow"}, memo_texts={0: "수정 <&>\n"},
                          new_memos=[new], destination=document)
        self.assertEqual([(memo.text, memo.author) for memo in saved.memos],
                         [("수정 <&>\n", "검토자 & A"), (base.memos[1].text, "Legacy"),
                          (new.text, "Leaflet")])
        self.assertEqual("".join(field.text for field in saved.fields), "Full name & date tomorrow")
        self.assertEqual([field.text for field in saved.fields if field.memo_ids], ["date"])
        with ZipFile(self.path) as archive:
            self.assertEqual(archive.read("BinData/image.png"), b"unchanged resource")
        base.save({}, destination=saved)
        with ZipFile(self.path) as archive:
            self.assertEqual(archive.read("Contents/section0.xml"), section_with_memos())

    def test_rich_memo_body_is_preserved(self):
        section = section_with_memos().replace(b"<hp:lineBreak/>", b"<hp:pic/>", 1)
        self.write_package(section=section)
        document = HwpxDocument(self.path)
        self.assertFalse(document.memos[0].editable)
        with self.assertRaises(ValueError):
            document.save({}, memo_texts={0: "Replace picture"})
        with ZipFile(self.path) as archive:
            self.assertEqual(archive.read("Contents/section0.xml"), section)

    def test_new_memo_preserves_line_geometry_and_rebases_utf16_offsets(self):
        cache = (b'<hp:linesegarray><hp:lineseg textpos="0" vertpos="0"/>'
                 b'<hp:lineseg textpos="11" vertpos="1800"/></hp:linesegarray>')
        section = SECTION.replace(b'Name &amp; date</hp:t></hp:run>',
                                  'A😀 target after</hp:t></hp:run>'.encode() + cache)
        self.write_package(section=section)
        document = HwpxDocument(self.path)
        memo = document.new_memo(document.memo_anchor("target", {}), "Review", "Leaflet", [])
        saved = document.save({}, new_memos=[memo])
        self.assertEqual(saved.memos[0].location_hint, ("target", "A😀 ", " after"))
        with ZipFile(self.path) as archive:
            data = archive.read("Contents/section0.xml")
            self.assertIn(cache.replace(b'textpos="11"', b'textpos="27"'), data)

    def test_locates_repeated_memo_text_by_context_and_keeps_ambiguous_locations_empty(self):
        import pymupdf
        from pdfeditor.hwpx_memo_location import MemoLocator

        with pymupdf.open() as pdf:
            pdf.new_page().insert_text((50, 80), "Alpha repeated phrase for reading")
            pdf.new_page().insert_text((50, 120), "Beta repeated phrase for review")
            locator = MemoLocator({"review": ("repeated phrase", "Beta ", " for review"),
                                   "ambiguous": ("repeated phrase", "", ""),
                                   "point": ("", "Beta ", "repeated phrase")})
            for index, page in enumerate(pdf):
                locator.add_page(index, page)
            locations = locator.locations()
        self.assertEqual(set(locations), {"review", "point"})
        self.assertEqual(locations["review"].page, 1)
        self.assertEqual(locations["point"].page, 1)
        self.assertGreater(locations["review"].rects[0][2], locations["point"].rects[0][2])

    def test_layout_locates_memo_in_empty_cell_and_repeated_heading(self):
        from pdfeditor.hwpx_memo_location import MemoLocation, layout_memo_locations, layout_sections

        end = b'<hp:ctrl><hp:fieldEnd beginIDRef="17"/></hp:ctrl>'
        cell = (b'<hp:t/>' + MEMO_FIELD + end + b'</hp:run></hp:p></hp:subList>'
                b'<hp:cellAddr colAddr="4" rowAddr="7"/>')
        section = SECTION.replace(b'<hp:t/>\n    </hp:run></hp:p></hp:subList>', cell)
        self.write_package(section=section)
        memo = HwpxDocument(self.path).memos[0]
        self.assertEqual(memo.location_hint, ("", "", ""))
        self.assertEqual(memo.layout_address, (1, 7, 4))

        layout = self.path.with_suffix(".txt")
        layout.write_text(
            "=== 1쪽 (트리 800.0x1000.0px) ===\n"
            "    Column       y= 10.0.. 990.0 h= 980.0 x= 10.0 w= 780.0 col=0\n"
            "      TextLine     y= 15.0.. 30.0 h= 15.0 x= 20.0 w= 760.0 pi=0 line=0\n"
            "=== 2쪽 (트리 800.0x1000.0px) ===\n"
            "    Column       y= 10.0.. 990.0 h= 980.0 x= 10.0 w= 780.0 col=0\n"
            "      TextLine     y= 25.0.. 40.0 h= 15.0 x= 20.0 w= 760.0 pi=0 line=0\n"
            "      Table        y= 50.0.. 150.0 h= 100.0 x= 30.0 w= 700.0 pi=1 ci=0\n"
            "        TableCell    y= 50.0.. 90.0 h= 40.0 x= 50.0 w= 100.0 r=7 c=4\n",
            encoding="utf-8")
        manifest = self.path.with_suffix(".json")
        manifest.write_text('{"pageCount":2,"pages":[{"section":0},{"section":1}]}')
        locations = layout_memo_locations(layout, layout_sections(manifest, 2, 2),
            [(600, 750)] * 2, {"empty": (1, *memo.layout_address), "heading": (1, 0)},
            {"heading": MemoLocation(0, ((20, 20, 40, 30),))})
        self.assertEqual(locations["empty"], MemoLocation(1, ((37.5, 37.5, 112.5, 67.5),)))
        self.assertEqual(locations["heading"].page, 1)

    def test_signed_package_can_be_read(self):
        self.write_package(signed=True)
        document = HwpxDocument(self.path)
        self.assertTrue(document.fields)
        with self.assertRaises(ValueError):
            document.save({0: "edit"})

    def test_rejects_manifest_encryption(self):
        self.write_package()
        with ZipFile(self.path, "a") as archive:
            archive.writestr("META-INF/manifest.xml",
                '<m:manifest xmlns:m="urn:example"><m:file-entry>'
                '<m:encryption-data/></m:file-entry></m:manifest>')
        with self.assertRaises(ValueError):
            HwpxDocument(self.path)

    def test_embedded_preview_ignores_missing_and_placeholder_images(self):
        from PIL import Image

        for size in (None, (1, 1), (96, 128)):
            with self.subTest(size=size):
                self.write_package()
                if size is None:
                    self.assertIsNone(embedded_preview(self.path))
                    continue
                png = io.BytesIO()
                Image.new("RGB", size).save(png, format="PNG")
                with ZipFile(self.path, "a") as archive:
                    archive.writestr("Preview/PrvImage.png", png.getvalue())
                expected = None if size == (1, 1) else png.getvalue()
                self.assertEqual(embedded_preview(self.path), expected)

    def test_bundled_rhwp_renderer_supports_pdf_and_layout_commands(self):
        import json
        import subprocess
        import pymupdf
        from pdfeditor.hwpx import renderer_path
        from pdfeditor.hwpx_memo_location import layout_sections

        renderer = renderer_path()
        if renderer is None:
            self.skipTest("Bundled rhwp.exe is not staged")

        env = dict(os.environ, RHWP_WEBFONT_OFFLINE="1")
        flags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
        spec = Path(self.folder.name) / "spec.json"
        spec.write_text(json.dumps({
            "version": "1",
            "title": "Renderer check",
            "blocks": [
                {"type": "paragraph", "text": "Leaflet HWPX verification text"},
            ],
        }), encoding="utf-8")
        subprocess.run(
            [renderer, "scaffold", str(spec), "-o", str(self.path)],
            env=env, check=True, capture_output=True, creationflags=flags,
        )

        pdf_out = Path(self.folder.name) / "preview.pdf"
        subprocess.run(
            [renderer, "export-pdf", str(self.path), "-o", str(pdf_out), "--fallback-mono", "Malgun Gothic"],
            env=env, check=True, capture_output=True, creationflags=flags,
        )
        with pymupdf.open(pdf_out) as doc:
            self.assertGreaterEqual(doc.page_count, 1)
            page_count = doc.page_count

        pages_json = Path(self.folder.name) / "pages.json"
        pages_res = subprocess.run(
            [renderer, "dump-pages", str(self.path), "--json"],
            env=env, check=True, capture_output=True, creationflags=flags,
        )
        pages_json.write_bytes(pages_res.stdout)
        self.assertEqual(layout_sections(pages_json, page_count, 1), (0,) * page_count)

        extents_res = subprocess.run(
            [renderer, "dump-extents", str(self.path)],
            env=env, check=True, capture_output=True, creationflags=flags,
        )
        self.assertIn(b"TextLine", extents_res.stdout)

    def test_hwp_filetypes_and_read_only_descriptor(self):
        self.assertTrue(is_hwp("sample.HWP"))
        self.assertFalse(is_hwp("sample.hwpx"))
        self.assertTrue(is_hancom_document("sample.HWP"))
        self.assertTrue(is_hancom_document("sample.HWPX"))
        self.assertFalse(is_hancom_document("sample.pdf"))

        bad_hwp = Path(self.folder.name) / "not_hwp.hwp"
        bad_hwp.write_bytes(b"not-an-ole2-file")
        with self.assertRaises(ValueError):
            HwpDocument(bad_hwp)
        self.assertIsNone(embedded_preview(bad_hwp))

    def test_bundled_rhwp_renders_hwp5_and_tab_stays_read_only(self):
        import importlib.util
        import json
        import subprocess
        import time
        import pymupdf
        from pdfeditor.hwpx import renderer_path

        renderer = renderer_path()
        if renderer is None:
            self.skipTest("Bundled rhwp.exe is not staged")

        env = dict(os.environ, RHWP_WEBFONT_OFFLINE="1")
        flags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
        spec = Path(self.folder.name) / "spec_hwp.json"
        spec.write_text(json.dumps({
            "version": "1",
            "title": "HWP5 Check",
            "blocks": [
                {"type": "paragraph", "text": "Leaflet HWP5 reader text"},
            ],
        }), encoding="utf-8")
        subprocess.run(
            [renderer, "scaffold", str(spec), "-o", str(self.path)],
            env=env, check=True, capture_output=True, creationflags=flags,
        )
        hwp_path = Path(self.folder.name) / "sample.hwp"
        subprocess.run(
            [renderer, "convert", str(self.path), str(hwp_path)],
            env=env, check=True, capture_output=True, creationflags=flags,
        )

        descriptor = HwpDocument(hwp_path)
        self.assertFalse(descriptor.editable)
        self.assertEqual(descriptor.fields, ())
        self.assertEqual(descriptor.memos, ())
        self.assertIsNone(embedded_preview(hwp_path))

        pdf_out = Path(self.folder.name) / "hwp_preview.pdf"
        subprocess.run(
            [renderer, "export-pdf", str(hwp_path), "-o", str(pdf_out), "--fallback-mono", "Malgun Gothic"],
            env=env, check=True, capture_output=True, creationflags=flags,
        )
        with pymupdf.open(pdf_out) as doc:
            self.assertGreaterEqual(doc.page_count, 1)
            self.assertIn("Leaflet HWP5 reader text", doc[0].get_text())

        if importlib.util.find_spec("PyQt5") is not None:
            from PyQt5.QtWidgets import QApplication
            from pdfeditor.legacy_app import new_window

            os.environ["QT_QPA_PLATFORM"] = "offscreen"
            app = QApplication.instance() or QApplication([])
            window = new_window(workspace_mode="editor")
            try:
                tab = window.open_in_tab(str(hwp_path))
                deadline = time.monotonic() + 30.0
                while tab.doc is None and getattr(tab, "_open_error", None) is None and time.monotonic() < deadline:
                    app.processEvents()
                    time.sleep(0.02)
                self.assertIsNone(getattr(tab, "_open_error", None))
                self.assertIsNotNone(tab.doc)
                self.assertFalse(tab._can_edit_text())
                self.assertFalse(tab.can_edit_source_memos())
                self.assertFalse(tab._edit_act.isEnabled())
                self.assertFalse(tab._save_act.isEnabled())
            finally:
                window.close()
                app.processEvents()
