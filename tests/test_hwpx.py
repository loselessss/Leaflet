import io
import os
from pathlib import Path
import tempfile
import unittest
from zipfile import ZipFile

from pdfeditor.hwpx import HwpxDocument, embedded_preview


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


class HwpxTests(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.addCleanup(self.folder.cleanup)
        self.path = Path(self.folder.name) / "sample.hwpx"

    def write_package(self, signed=False):
        with ZipFile(self.path, "w") as archive:
            archive.writestr("mimetype", b"application/hwp+zip")
            archive.writestr("Contents/section0.xml", SECTION)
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
