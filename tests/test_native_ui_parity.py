"""Regression tests verifying native shell parity, i18n, search OCR offer, sidecar autosave, and policy guards."""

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
            p1.insert_text((40, 80), "Unique Target Page 2")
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

        # Search & thumbnail filter
        self.assertGreaterEqual(data["searchHitCount"], 1)
        self.assertEqual(data["filteredThumbCount"], 1)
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


if __name__ == "__main__":
    unittest.main()
