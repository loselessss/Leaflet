import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch


class NativeEmbeddedModeTests(unittest.TestCase):
    def test_child_inherits_policy_and_opens_in_separate_process(self):
        from pdfeditor.app import new_window
        with patch("pdfeditor.app.subprocess.Popen") as launch:
            first = new_window("test.pdf", read_only=True)
            second = first.new_window()
            self.assertFalse(second.updates_enabled)
            self.assertEqual(launch.call_count, 2)
            for call in launch.call_args_list:
                command = call.args[0]
                self.assertEqual(Path(command[0]).name, "leaflet-qt.exe")
                self.assertIn("--embedded", command)
                self.assertIn("--read-only", command)

    def test_import_without_gui_bindings(self):
        import subprocess
        subprocess.run([sys.executable, "-B", "-S", "-c",
                        "from pdfeditor.app import AppWindow; assert not AppWindow().updates_enabled"],
                       check=True)

    def test_native_shell_embedded_readonly_policy(self):
        import json
        import subprocess
        import pymupdf
        exe = Path(__file__).resolve().parents[1] / "native" / "bin" / "qt_shell" / "leaflet-qt.exe"
        if os.name != "nt" or not exe.is_file():
            self.skipTest("leaflet-qt.exe is not built")
        with tempfile.TemporaryDirectory() as tmp:
            pdf = Path(tmp) / "embedded_policy.pdf"
            with pymupdf.open() as doc:
                doc.new_page(width=300, height=400).insert_text((30, 60), "Embedded Policy Test")
                doc.save(pdf)
            env = os.environ.copy()
            env.pop("QT_QPA_PLATFORM", None)
            env["LEAFLET_SMOKE_SETTINGS"] = str(Path(tmp) / "settings.json")
            proc = subprocess.run(
                [str(exe), "--embedded", "--read-only", "--smoke", str(pdf)],
                env=env,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=60,
            )
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            lines = [ln.strip() for ln in proc.stdout.splitlines() if ln.strip().startswith("{")]
            self.assertTrue(lines, proc.stdout)
            data = json.loads(lines[-1])
            self.assertTrue(data.get("ok"), data)
            self.assertTrue(data["embedded"])
            self.assertTrue(data["readOnly"])
            self.assertFalse(data["updaterEnabled"])
            self.assertTrue(data["editorBlocked"])


class NativeEmbeddedModeRuntimeTests(unittest.TestCase):
    def test_native_cpp_embedded_mode_runtime_suite(self):
        if os.name != "nt":
            self.skipTest("Windows native runtime test")
        from tests.test_native_runtime_regressions import _make_pdf, run_native_self_test
        with tempfile.TemporaryDirectory() as td:
            pdf = _make_pdf(Path(td) / "embedded.pdf", "Embedded", pages=1)
            data = run_native_self_test("embedded_mode", [str(pdf)], extra_flags=["--embedded"])
            self.assertTrue(data["ok"], data)


if __name__ == "__main__":
    unittest.main()
