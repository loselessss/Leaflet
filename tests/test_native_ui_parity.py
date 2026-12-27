"""Regression tests verifying native shell parity, i18n, search OCR offer, sidecar autosave, and policy guards."""

import ctypes
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

import pymupdf


ROOT = Path(__file__).resolve().parents[1]
QT_SHELL_EXE = ROOT / "native" / "bin" / "qt_shell" / "leaflet-qt.exe"


def _parse_last_json_line(stdout: str) -> dict:
    for line in reversed(stdout.splitlines()):
        s = line.strip()
        if s.startswith("{") and s.endswith("}"):
            return json.loads(s)
    raise AssertionError(f"No JSON line in stdout:\n{stdout}")


@unittest.skipUnless(os.name == "nt", "Windows native shell tests")
class NativeUiParityTests(unittest.TestCase):
    def setUp(self):
        if not QT_SHELL_EXE.is_file():
            self.skipTest("leaflet-qt.exe is not built")
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.settings_path = self.root / "settings.json"

        self.pdf_path = self.root / "parity_sample.pdf"
        with pymupdf.open() as doc:
            p0 = doc.new_page(width=400, height=560)
            p0.insert_text((40, 80), "Hello Parity Page 1")
            p1 = doc.new_page(width=400, height=560)
            for idx in range(30):
                p1.insert_text((40, 40 + idx * 16), "Unique Target Page 2")
            doc.save(self.pdf_path)

        self.scan_pdf_path = self.root / "scan_only.pdf"
        with pymupdf.open() as doc:
            p = doc.new_page(width=400, height=560)
            p.draw_rect((40, 40, 360, 520), color=(0.2, 0.2, 0.2), fill=(0.95, 0.95, 0.95))
            doc.save(self.scan_pdf_path)

    def _run_shell(self, args: list[str], *, ui_lang: str) -> dict:
        env = os.environ.copy()
        env.pop("QT_QPA_PLATFORM", None)
        env["LEAFLET_SMOKE_SETTINGS"] = str(self.settings_path)
        env["SPDF_UI_LANGUAGE"] = ui_lang
        env["PYTHONUTF8"] = "1"
        env["PYTHONIOENCODING"] = "utf-8"
        proc = subprocess.run(
            [str(QT_SHELL_EXE), *args],
            cwd=ROOT,
            env=env,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=60,
        )
        self.assertEqual(
            proc.returncode, 0,
            f"Exit {proc.returncode}\nSTDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}",
        )
        return _parse_last_json_line(proc.stdout)

    def test_parity_smoke_korean_and_all_features(self):
        data = self._run_shell(
            ["--smoke-parity", str(self.pdf_path), "--scan-pdf", str(self.scan_pdf_path)],
            ui_lang="ko",
        )
        self.assertTrue(data.get("ok"), data)
        self.assertEqual(data["pages"], 2)

        # i18n (Korean)
        self.assertEqual(data["uiLanguage"], "ko")
        self.assertEqual(data["qtSaveButton"], "저장")

        # Live renderer switch & cache settings
        self.assertTrue(data["rendererSwitchedToCpu"])
        self.assertTrue(data["rendererSwitchedBack"])
        self.assertEqual(data["renderCacheMbApplied"], 512)
        self.assertTrue(data["cacheMenuPresent"])

        # Appearance & document night
        self.assertTrue(data["appearanceDarkDoc"])
        self.assertTrue(data["appearanceDarkUiOnly"])
        self.assertTrue(data["appearanceLight"])

        # Navigation history, view rotation & reopen closed tab
        self.assertEqual(data["pageAfterJump"], 1)
        self.assertEqual(data["pageAfterBack"], 0)
        self.assertEqual(data["pageAfterForward"], 1)
        self.assertEqual(data["rotationAfterCw"], 90)
        self.assertEqual(data["tabsAfterClose"], 0)
        self.assertEqual(data["tabsAfterReopen"], 1)

        # Search & thumbnail filter (multi-hit on single page)
        self.assertGreaterEqual(data["searchHitCount"], 25)
        self.assertEqual(data["searchCurrentPage"], 1)
        self.assertEqual(data["filteredThumbCount"], 1)
        self.assertGreaterEqual(data["renderedFilteredThumbs"], 1)
        self.assertEqual(data["unfilteredThumbCount"], 2)

        # Scanned PDF OCR offer banner
        self.assertTrue(data["scanOcrOfferVisible"])

        # Annotation sidecar autosave (non-modifying original PDF)
        self.assertTrue(data["sidecarExists"])
        self.assertTrue(data["sidecarValid"])
        self.assertTrue(data["originalPdfUnchanged"])
        self.assertFalse(data["unsavedAfterSidecar"])
        self.assertTrue(data["sidecarRestoredOnReopen"])

        sidecar_path = Path(str(self.pdf_path) + ".spdf-annotations.json")
        self.assertTrue(sidecar_path.is_file())
        payload = json.loads(sidecar_path.read_text(encoding="utf-8"))
        self.assertEqual(payload.get("format"), "spdf-annotations")
        self.assertEqual(payload.get("version"), 1)
        self.assertTrue(payload.get("operations"))

    def test_parity_smoke_english_translation(self):
        data = self._run_shell(["--smoke-parity", str(self.pdf_path)], ui_lang="en")
        self.assertTrue(data.get("ok"), data)
        self.assertEqual(data["uiLanguage"], "en")
        self.assertEqual(data["trFileMenu"], "&File")
        self.assertEqual(data["trEditMenu"], "&Edit")
        self.assertEqual(data["trViewMenu"], "&View")
        self.assertEqual(data["trHelpMenu"], "&Help")
        self.assertEqual(data["menuBarFirst"], "&File")

    def test_embedded_readonly_blocks_editor_and_updater(self):
        data = self._run_shell(
            ["--embedded", "--read-only", "--smoke", str(self.pdf_path)],
            ui_lang="ko",
        )
        self.assertTrue(data.get("ok"), data)
        self.assertTrue(data["embedded"])
        self.assertTrue(data["readOnly"])
        self.assertFalse(data["updaterEnabled"])
        self.assertTrue(data["editorBlocked"])

    def test_pdfa_banner_and_save_wiring_present(self):
        reader_h = (ROOT / "native" / "qt_shell" / "src" / "reader_tab.h").read_text(encoding="utf-8")
        reader_cpp = (ROOT / "native" / "qt_shell" / "src" / "reader_tab.cpp").read_text(encoding="utf-8")
        main_cpp = (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")
        editor_cpp = (ROOT / "native" / "qt_shell" / "src" / "native_editor.cpp").read_text(encoding="utf-8")
        tools_h = (ROOT / "native" / "qt_shell" / "src" / "pdf_tools_dialogs.h").read_text(encoding="utf-8")

        self.assertIn("isPdfAProtected()", reader_h)
        self.assertIn("unlockPdfAEditing()", reader_h)
        self.assertIn("infoBannerActionBtn_", reader_cpp)
        self.assertIn("unlockPdfAEditing", reader_cpp)
        self.assertIn("savePdfAAct_", main_cpp)
        self.assertIn("showSavePdfADialog", main_cpp)
        self.assertIn("showSavePdfADialog", editor_cpp)
        self.assertIn("save_pdfa", tools_h)
        self.assertIn("PDF/A-2b", tools_h)

        # Slim PDF/A & mode banner + per-tab editor management + on-canvas double-click inline edit + 3-button close
        self.assertIn("setMaximumHeight(36)", reader_cpp)
        self.assertIn("QSizePolicy::Fixed", reader_cpp)
        self.assertIn("attachEditor", reader_cpp)
        self.assertIn("detachEditor", reader_cpp)
        self.assertIn("isEditing()", reader_h)
        self.assertIn("captionTabBar_->setVisible(!presentationActive_)", main_cpp)
        self.assertNotIn("activeEditor_", main_cpp)
        self.assertIn("editDoubleClickTextRequested", editor_cpp)
        self.assertIn("pageRectToCanvasRect", editor_cpp)
        self.assertIn("inlineCanvasTextEdit", editor_cpp)
        self.assertIn("inlineCanvasFormatBar", editor_cpp)
        self.assertNotIn("QDialog palette(", editor_cpp)
        self.assertIn("적용", editor_cpp)
        self.assertIn("미적용", editor_cpp)
        self.assertIn("취소", editor_cpp)

    def _load_mupdf_bridge(self):
        dll_path = ROOT / "native" / "bin" / "leaflet_mupdf_path.dll"
        if not dll_path.is_file():
            self.skipTest("leaflet_mupdf_path.dll is not built")
        mupdf_dir = Path(pymupdf.__file__).parent
        os.add_dll_directory(str(mupdf_dir))
        dll = ctypes.CDLL(str(dll_path))
        dll.leaflet_pdf_free.argtypes = [ctypes.c_void_p]
        dll.leaflet_pdf_search_page.argtypes = [
            ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p,
            ctypes.POINTER(ctypes.c_float), ctypes.c_int, ctypes.POINTER(ctypes.c_int),
        ]
        dll.leaflet_pdf_search_page.restype = ctypes.c_int
        dll.leaflet_pdf_search_open.argtypes = [ctypes.c_char_p]
        dll.leaflet_pdf_search_open.restype = ctypes.c_void_p
        dll.leaflet_pdf_search_chunk.argtypes = [
            ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int, ctypes.c_int,
            ctypes.c_int, ctypes.POINTER(ctypes.c_char_p),
        ]
        dll.leaflet_pdf_search_chunk.restype = ctypes.c_int
        dll.leaflet_pdf_search_close.argtypes = [ctypes.c_void_p]
        dll.leaflet_pdf_has_permission.argtypes = [ctypes.c_char_p, ctypes.c_int]
        dll.leaflet_pdf_has_permission.restype = ctypes.c_int
        dll.leaflet_pdf_select_text.argtypes = [
            ctypes.c_char_p, ctypes.c_int, ctypes.c_float, ctypes.c_float,
            ctypes.c_float, ctypes.c_float, ctypes.POINTER(ctypes.c_float),
            ctypes.c_int, ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_char_p),
        ]
        dll.leaflet_pdf_select_text.restype = ctypes.c_int
        dll.leaflet_pdf_word_at.argtypes = [
            ctypes.c_char_p, ctypes.c_int, ctypes.c_float, ctypes.c_float,
            ctypes.POINTER(ctypes.c_float), ctypes.POINTER(ctypes.c_char_p),
        ]
        dll.leaflet_pdf_word_at.restype = ctypes.c_int
        dll.leaflet_pdf_reading_order_text.argtypes = [
            ctypes.c_char_p, ctypes.c_int, ctypes.c_float, ctypes.c_float,
            ctypes.c_float, ctypes.c_float, ctypes.POINTER(ctypes.c_char_p),
        ]
        dll.leaflet_pdf_reading_order_text.restype = ctypes.c_int
        return dll

    def test_search_multi_hit_dll_and_real_pdfs(self):
        dll = self._load_mupdf_bridge()

        # Synthetic single-page PDF with 40 hits for the same needle.
        multi_pdf = self.root / "multi_hit.pdf"
        with pymupdf.open() as doc:
            page = doc.new_page(width=400, height=800)
            for idx in range(40):
                page.insert_text((36, 24 + idx * 18), f"alpha beta needle {idx}")
            doc.save(multi_pdf)

        targets = [multi_pdf]
        for rel in [
            ROOT / "test" / "crash" / "MENUAL (수정본)rev-01.pdf",
            ROOT / "test" / "GPU renderer" / "87TENTGO4D46HDP.gzip.PDF",
            ROOT / "test" / "GPU renderer" / "ACB 2019 포스터_신상규.pdf",
        ]:
            if rel.is_file():
                targets.append(rel)

        for target in targets:
            path_bytes = str(target).encode("utf-8")
            with self.subTest(pdf=target.name):
                h = dll.leaflet_pdf_search_open(path_bytes)
                self.assertTrue(h, f"Failed to open {target}")
                try:
                    for needle in (b"needle" if target == multi_pdf else b"a", b"1"):
                        raw = ctypes.c_char_p()
                        ok = dll.leaflet_pdf_search_chunk(h, needle, 0, 12, 1000, ctypes.byref(raw))
                        self.assertEqual(ok, 1)
                        payload = json.loads((raw.value or b"[]").decode("utf-8"))
                        if raw.value:
                            dll.leaflet_pdf_free(raw)
                        self.assertIsInstance(payload, list)
                        if target == multi_pdf and needle == b"needle":
                            self.assertEqual(len(payload), 40)
                finally:
                    dll.leaflet_pdf_search_close(h)

                buf = (ctypes.c_float * (256 * 4))()
                count = ctypes.c_int(0)
                needle_page = b"needle" if target == multi_pdf else b"a"
                ok_page = dll.leaflet_pdf_search_page(path_bytes, 0, needle_page, buf, 256, ctypes.byref(count))
                self.assertEqual(ok_page, 1)
                if target == multi_pdf:
                    self.assertEqual(count.value, 40)

    def test_copy_and_print_permissions_enforced(self):
        dll = self._load_mupdf_bridge()
        locked_pdf = self.root / "locked_perms.pdf"
        with pymupdf.open() as doc:
            page = doc.new_page(width=400, height=400)
            page.insert_text((40, 80), "Restricted Secret Text")
            doc.save(
                locked_pdf,
                encryption=pymupdf.PDF_ENCRYPT_AES_256,
                owner_pw="owner",
                user_pw="",
                permissions=0,
            )

        path_bytes = str(locked_pdf).encode("utf-8")
        self.assertEqual(dll.leaflet_pdf_has_permission(path_bytes, 0), 0)
        self.assertEqual(dll.leaflet_pdf_has_permission(path_bytes, 1), 0)

        rect_buf = (ctypes.c_float * (64 * 4))()
        rect_count = ctypes.c_int(0)
        text_ptr = ctypes.c_char_p()
        self.assertEqual(
            dll.leaflet_pdf_select_text(
                path_bytes, 0, 0.0, 0.0, 400.0, 400.0, rect_buf, 64,
                ctypes.byref(rect_count), ctypes.byref(text_ptr),
            ),
            0,
        )
        word_rect = (ctypes.c_float * 4)()
        word_ptr = ctypes.c_char_p()
        self.assertEqual(
            dll.leaflet_pdf_word_at(path_bytes, 0, 60.0, 80.0, word_rect, ctypes.byref(word_ptr)),
            0,
        )
        ro_ptr = ctypes.c_char_p()
        self.assertEqual(
            dll.leaflet_pdf_reading_order_text(path_bytes, 0, 0.0, 0.0, 0.0, 0.0, ctypes.byref(ro_ptr)),
            0,
        )


if __name__ == "__main__":
    unittest.main()
