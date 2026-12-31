import re
import unittest
from pathlib import Path

from pdfeditor.meta import APP_VERSION


ROOT = Path(__file__).resolve().parents[1]


class ReleasePackagingTests(unittest.TestCase):
    def test_standalone_starts_in_reader_workspace(self):
        entry = (ROOT / "native/qt_shell/src/main.cpp").read_text(encoding="utf-8")
        self.assertIn('QString workspace = QStringLiteral("reader")', entry)
        self.assertIn('arg == QStringLiteral("--workspace")', entry)
        self.assertIn('workspace = QString::fromLocal8Bit(argv[++i])', entry)
        self.assertIn('if (workspace == QStringLiteral("editor"))', entry)
        from pdfeditor import settings
        from unittest.mock import patch
        with patch.object(settings, "_load", return_value={}):
            self.assertEqual(settings.startup_workspace(), "reader")

    def test_standalone_entry_point_uses_native_file_dialogs(self):
        entry = (ROOT / "pdfeditor" / "__main__.py").read_text(
            encoding="utf-8")
        self.assertNotIn("AA_DontUseNativeDialogs", entry)

    def test_application_and_installer_versions_match(self):
        installer = (ROOT / "packaging/installer.iss").read_text(encoding="utf-8")
        match = re.search(
            r'^#define MyAppVersion "([^"]+)"$', installer, re.MULTILINE)
        self.assertIsNotNone(match)
        self.assertEqual(match.group(1), APP_VERSION)

    def test_installer_offers_english_and_korean(self):
        installer = Path("packaging/installer.iss").read_text(encoding="utf-8-sig")
        self.assertIn('Name: "english"', installer)
        self.assertIn('Name: "korean"', installer)
        self.assertIn("ShowLanguageDialog=yes", installer)
        self.assertIn('ValueName: "UILanguage"', installer)

    def test_registered_document_type_is_simply_pdf(self):
        installer = (ROOT / "packaging/installer.iss").read_text(encoding="utf-8")
        self.assertIn(
            'Subkey: "Software\\Classes\\{#MyProgId}"; '
            'ValueType: string; ValueData: "PDF";', installer)
        registration = (ROOT / "tools/windows/register_filetype.py").read_text(
            encoding="utf-8")
        self.assertIn('(".pdf", PROG_ID, "PDF", "spdf_doc.ico")', registration)
        self.assertNotIn("PDF / Illustrator Document", installer)
        self.assertNotIn("PDF / Illustrator Document", registration)

    def test_localized_release_documents_include_current_version(self):
        for name in (
                "README.md", "README.ko.md", "docs/releases/CHANGELOG.md",
                "docs/releases/CHANGELOG.ko.md", "docs/releases/RELEASE_NOTES.md",
                "docs/releases/RELEASE_NOTES.ko.md"):
            content = (ROOT / name).read_text(encoding="utf-8")
            self.assertIn(APP_VERSION, content, name)

        self.assertIn(
            "[한국어](README.ko.md)",
            (ROOT / "README.md").read_text(encoding="utf-8"))
        self.assertIn(
            "[English](README.md)",
            (ROOT / "README.ko.md").read_text(encoding="utf-8"))

    def test_version_tag_builds_github_release(self):
        workflow = (
            ROOT / ".github" / "workflows" / "release.yml"
        ).read_text(encoding="utf-8")
        self.assertIn('      - "v*.*.*"', workflow)
        self.assertIn("cmd /c tools\\build\\build_exe.bat", workflow)
        self.assertIn("cmd /c tools\\build\\build_installer.bat", workflow)
        self.assertIn("python -m tools.ci.run_tests", workflow)
        self.assertIn("Get-FileHash -Algorithm SHA256", workflow)
        self.assertIn("Leaflet_Setup_latest.exe", workflow)
        self.assertNotIn('$compatInstaller', workflow)
        self.assertNotIn('sPDF_Setup_', workflow)
        self.assertIn("gh release create", workflow)
        self.assertIn("python -m tools.release.release_notes", workflow)
        self.assertIn("--release-notes docs/releases/RELEASE_NOTES.md", workflow)
        self.assertIn("--release-notes-ko docs/releases/RELEASE_NOTES.ko.md", workflow)
        self.assertIn("--notes-file release-notes.md", workflow)
        self.assertNotIn("--generate-notes", workflow)
        self.assertIn("gh release edit", workflow)
        self.assertIn("gh release upload", workflow)
        self.assertIn("--clobber", workflow)
        self.assertIn("contents: write", workflow)

    def test_both_executables_have_windows_version_resources(self):
        cmake = (ROOT / "native/qt_shell/CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn("leaflet.rc.in", cmake)
        self.assertIn("leaflet_worker.rc.in", cmake)
        self.assertIn("leaflet_editor.rc", cmake)
        self.assertIn("leaflet_ocr.rc", cmake)
        self.assertIn("assets/spdf.ico", cmake)

    def test_installer_shortcuts_use_same_app_id_as_runtime(self):
        installer = (ROOT / "packaging/installer.iss").read_text(encoding="utf-8")
        integration = (
            ROOT / "pdfeditor" / "windows_integration.py"
        ).read_text(encoding="utf-8")
        app_id = re.search(
            r'^#define MyAppUserModelId "([^"]+)"$',
            installer, re.MULTILINE).group(1)
        runtime_app_id = re.search(
            r'^APP_USER_MODEL_ID = ["\']([^"\']+)["\']$',
            integration, re.MULTILINE).group(1)
        self.assertEqual(runtime_app_id, app_id)
        self.assertEqual(installer.count('AppUserModelID: "{#MyAppUserModelId}"'), 2)
        self.assertEqual(installer.count('AppUserModelID: "{#MyEditorAppUserModelId}"'), 2)
        from pdfeditor.windows_integration import EDITOR_APP_USER_MODEL_ID
        self.assertIn('#define MyEditorAppUserModelId "%s"' % EDITOR_APP_USER_MODEL_ID, installer)
        worker = (ROOT / "pdfeditor" / "ocr_worker_main.py").read_text(encoding="utf-8")
        self.assertIn("set_current_process_app_id()", worker)

    def test_installer_creates_leaflet_and_editor_shortcuts(self):
        installer = (ROOT / "packaging/installer.iss").read_text(encoding="utf-8")
        for target in ("{group}", "{autodesktop}"):
            self.assertIn(
                'Name: "%s\\{cm:ReaderShortcut}"' % target, installer)
            self.assertIn(
                'Name: "%s\\{cm:EditorShortcut}"' % target, installer)
        self.assertEqual(installer.count('Parameters: "--workspace reader"'), 4)
        self.assertEqual(installer.count('Parameters: "--workspace editor"'), 2)
        self.assertEqual(installer.count("Tasks: desktopicons"), 2)
        self.assertIn("Flags: unchecked", installer)
        self.assertIn("english.ReaderShortcut=Leaflet\n", installer)
        self.assertIn("korean.ReaderShortcut=Leaflet\n", installer)
        self.assertIn("korean.EditorShortcut=Leaflet 편집기", installer)
        for target in ("{group}", "{autodesktop}"):
            self.assertIn(
                'Type: files; Name: "%s\\{#MyAppName}.lnk"' % target,
                installer)
            for name in ("Leaflet Reader.lnk", "Leaflet 리더.lnk",
                         "sPDF Reader.lnk", "sPDF Editor.lnk",
                         "sPDF 리더.lnk", "sPDF 편집기.lnk"):
                self.assertIn(
                    'Type: files; Name: "%s\\%s"' % (target, name), installer)

    def test_installer_registers_pdf_illustrator_and_eps_open_with(self):
        installer = (ROOT / "packaging/installer.iss").read_text(encoding="utf-8")
        self.assertIn(
            'Subkey: "Software\\Classes\\.pdf\\OpenWithProgids"',
            installer)
        self.assertIn(
            'Subkey: "Software\\Classes\\.ai\\OpenWithProgids"',
            installer)
        self.assertIn('ValueName: ".ai"', installer)
        self.assertIn(
            'Subkey: "Software\\Classes\\.eps\\OpenWithProgids"',
            installer)
        self.assertIn('ValueName: "{#MyEpsProgId}"', installer)
        self.assertIn(
            'Subkey: "Software\\Classes\\{#MyEpsProgId}\\shell\\open\\command"',
            installer)
        self.assertIn('ValueName: ".eps"', installer)

    def test_editor_disables_dialog_context_help_before_display(self):
        editor = (ROOT / "native/qt_shell/src/native_editor.cpp").read_text(encoding="utf-8")
        self.assertLess(
            editor.index("d.setWindowFlag(Qt::WindowContextHelpButtonHint, false)"),
            editor.index("d.exec()"),
        )
        ocr = (ROOT / "native/qt_shell/src/ocr_dialog.cpp").read_text(encoding="utf-8")
        self.assertLess(
            ocr.index("dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false)"),
            ocr.index("dialog.exec()"),
        )

    def test_pyinstaller_spec_removed_and_native_verifier_guards_payload(self):
        self.assertFalse((ROOT / "packaging/spdf.spec").exists())
        verifier = (ROOT / "tools/build/verify_qt_package.py").read_text(encoding="utf-8")
        self.assertNotIn("PyInstaller", verifier)
        for token in ("pyqt", "cv2", "libscipy_openblas", "ocr/mupdfcpp64.dll"):
            self.assertIn(token, verifier)


if __name__ == "__main__":
    unittest.main()
