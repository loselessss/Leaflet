"""End-to-end tests for the native C++ ONNX Runtime leaflet-ocr.exe worker."""
import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import time
import unittest

import pymupdf

OCR_EXE = Path(__file__).resolve().parents[1] / "native" / "bin" / "qt_shell" / "ocr" / "leaflet-ocr.exe"
EDITOR_EXE = Path(__file__).resolve().parents[1] / "native" / "bin" / "qt_shell" / "leaflet-editor.exe"
MALGUN_FONT = Path("C:/Windows/Fonts/malgun.ttf")


def run_ocr(job, *, check=True):
    start = time.perf_counter()
    proc = subprocess.run(
        [str(OCR_EXE)],
        input=(json.dumps(job, ensure_ascii=False) + "\n").encode("utf-8"),
        capture_output=True,
        timeout=120,
    )
    elapsed = time.perf_counter() - start
    events = []
    for raw in proc.stdout.splitlines():
        if raw.startswith(b"{"):
            events.append(json.loads(raw.decode("utf-8")))
    if check and (proc.returncode != 0 or any(e.get("type") == "error" for e in events)):
        raise AssertionError(f"leaflet-ocr failed (rc={proc.returncode}): {events or proc.stderr.decode(errors='replace')}")
    return proc.returncode, events, elapsed


def make_scan_pdf(path, draw_fn, *, width=480, height=160, zoom=2.0, password=None):
    with pymupdf.open() as text_doc, pymupdf.open() as scan:
        page = text_doc.new_page(width=width, height=height)
        draw_fn(page)
        pix = page.get_pixmap(matrix=pymupdf.Matrix(zoom, zoom), alpha=False)
        scan.new_page(width=width, height=height).insert_image(page.rect, pixmap=pix)
        if password:
            scan.save(path, encryption=pymupdf.PDF_ENCRYPT_AES_256, user_pw=password, owner_pw="owner")
        else:
            scan.save(path)


@unittest.skipUnless(
    OCR_EXE.is_file() or os.environ.get("LEAFLET_STRICT_NATIVE_TESTS") == "1",
    "leaflet-ocr.exe not built",
)
class NativeOcrCppTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not OCR_EXE.is_file():
            raise AssertionError("leaflet-ocr.exe not built (required under --strict-native)")
    def test_english_roundtrip_with_native_editor(self):
        with TemporaryDirectory() as tmp:
            src = Path(tmp) / "scan_en.pdf"
            out = Path(tmp) / "searchable_en.pdf"
            make_scan_pdf(src, lambda p: p.insert_text((40, 90), "LEAFLET 12345", fontsize=42))
            _, events, elapsed = run_ocr({"path": str(src), "pages": [0], "engine": "rapidocr"})
            print(f"[native-ocr] english scan: {elapsed:.3f}s")
            items = next(e["items"] for e in events if e["type"] == "page")
            self.assertTrue(items)
            self.assertTrue(any(e["type"] == "done" for e in events))

            ed = subprocess.run(
                [str(EDITOR_EXE)],
                input=json.dumps({
                    "source": str(src),
                    "output": str(out),
                    "operations": [{"action": "ocr", "page": 0, "items": items}],
                }).encode("utf-8"),
                capture_output=True,
                check=True,
                timeout=30,
            )
            self.assertEqual(ed.returncode, 0)
            with pymupdf.open(out) as doc:
                text = "".join(doc[0].get_text().split())
                self.assertEqual(text, "LEAFLET12345")

    @unittest.skipUnless(MALGUN_FONT.is_file(), "Malgun Gothic font missing")
    def test_korean_and_digits_scan(self):
        with TemporaryDirectory() as tmp:
            src = Path(tmp) / "scan_ko.pdf"
            make_scan_pdf(
                src,
                lambda p: p.insert_text(
                    (36, 95), "리플릿 영수증 12345",
                    fontname="malgun", fontfile=str(MALGUN_FONT), fontsize=36,
                ),
                width=560, height=160, zoom=2.0,
            )
            _, events, elapsed = run_ocr({"path": str(src), "pages": [0], "engine": "rapidocr"})
            print(f"[native-ocr] korean scan: {elapsed:.3f}s")
            items = next(e["items"] for e in events if e["type"] == "page")
            joined = " ".join(it[4] for it in items)
            print(f"[native-ocr] korean recognized: {joined!r}")
            self.assertIn("리플릿", joined)
            self.assertIn("영수증", joined)
            self.assertIn("12345", joined)

    def test_two_column_left_before_right(self):
        with TemporaryDirectory() as tmp:
            src = Path(tmp) / "scan_2col.pdf"

            def draw_two_col(p):
                for i in range(12):
                    y = 60 + i * 38
                    p.insert_text((40, y), f"LEFT COLUMN LINE {i + 1} ALPHA BETA GAMMA", fontsize=14)
                    p.insert_text((440, y), f"RIGHT COLUMN LINE {i + 1} DELTA EPSILON ZETA", fontsize=14)

            make_scan_pdf(src, draw_two_col, width=800, height=560, zoom=2.5)
            _, events, elapsed = run_ocr({"path": str(src), "pages": [0], "engine": "rapidocr"})
            print(f"[native-ocr] 2-column scan: {elapsed:.3f}s")
            items = next(e["items"] for e in events if e["type"] == "page")
            left_indices = [i for i, it in enumerate(items) if "LEFT" in it[4]]
            right_indices = [i for i, it in enumerate(items) if "RIGHT" in it[4]]
            self.assertTrue(left_indices and right_indices, f"Unexpected items: {items}")
            self.assertLess(max(left_indices), min(right_indices), f"Order mismatch: {items}")

    def test_encrypted_pdf_auth_and_reject(self):
        with TemporaryDirectory() as tmp:
            src = Path(tmp) / "scan_enc.pdf"
            make_scan_pdf(src, lambda p: p.insert_text((40, 90), "SECRET 99", fontsize=42), password="pw123")

            rc, events, _ = run_ocr({"path": str(src), "pages": [0], "password": "wrong"}, check=False)
            self.assertNotEqual(rc, 0)
            self.assertTrue(any(e.get("type") == "error" for e in events))

            _, events, _ = run_ocr({"path": str(src), "pages": [0], "password": "pw123"})
            items = next(e["items"] for e in events if e["type"] == "page")
            joined = "".join(it[4].replace(" ", "") for it in items)
            self.assertIn("SECRET99", joined)

    def test_rejects_vl_engine(self):
        rc, events, _ = run_ocr({"path": "unused.pdf", "pages": [0], "engine": "vl"}, check=False)
        self.assertNotEqual(rc, 0)
        self.assertTrue(any(e.get("type") == "error" for e in events))

    def test_pooled_raster_protocol(self):
        with TemporaryDirectory() as tmp:
            src = Path(tmp) / "scan_pool.pdf"
            make_scan_pdf(src, lambda p: p.insert_text((40, 90), "POOL 777", fontsize=42))
            with pymupdf.open(src) as doc:
                pix = doc[0].get_pixmap(matrix=pymupdf.Matrix(2.0, 2.0), alpha=False)
                raw = pix.samples
                hdr = json.dumps({"width": pix.width, "height": pix.height, "zoom": 2.0, "size": len(raw)}) + "\n"

            proc = subprocess.Popen(
                [str(OCR_EXE)],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
            )
            try:
                proc.stdin.write((json.dumps({"pages": [0], "pooled_raster": True}) + "\n").encode("utf-8"))
                proc.stdin.flush()
                req = json.loads(proc.stdout.readline().decode("utf-8"))
                self.assertEqual(req["type"], "raster")
                self.assertEqual(req["page"], 0)
                proc.stdin.write(hdr.encode("utf-8"))
                proc.stdin.write(raw)
                proc.stdin.flush()
                proc.stdin.close()

                events = [json.loads(line.decode("utf-8")) for line in proc.stdout.read().splitlines() if line.startswith(b"{")]
                rc = proc.wait(timeout=60)
                self.assertEqual(rc, 0)
                items = next(e["items"] for e in events if e["type"] == "page")
                joined = "".join(it[4].replace(" ", "") for it in items)
                self.assertIn("POOL777", joined)
                self.assertTrue(any(e["type"] == "done" for e in events))
            finally:
                if proc.poll() is None:
                    proc.kill()
                for stream in (proc.stdin, proc.stdout, proc.stderr):
                    if stream:
                        stream.close()

    def test_page_adjustments_brightness_contrast_improves_faint_scan(self):
        with TemporaryDirectory() as tmp:
            src = Path(tmp) / "faint_scan.pdf"

            def draw_faint(page):
                page.draw_rect(page.rect, color=None, fill=(0.94, 0.94, 0.94))
                page.insert_text((40, 100), "FAINT 2026", fontsize=44, color=(0.76, 0.76, 0.76))

            make_scan_pdf(src, draw_faint)
            rc, events, _ = run_ocr({
                "path": str(src),
                "pages": [0],
                "preprocess": False,
                "page_adjustments": {
                    "0": {"brightness": -100, "contrast": 100},
                },
            })
            self.assertEqual(rc, 0)
            items = next(e["items"] for e in events if e["type"] == "page")
            joined = "".join(it[4].replace(" ", "") for it in items)
            self.assertIn("FAINT", joined.upper(), f"OCR failed on adjusted faint scan: {items}")
            self.assertIn("2026", joined, f"OCR failed on adjusted faint scan: {items}")
