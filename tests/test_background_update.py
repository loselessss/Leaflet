import hashlib
import importlib.util
from pathlib import Path
from types import SimpleNamespace
from tempfile import TemporaryDirectory
from unittest import TestCase, skipUnless
from unittest.mock import patch

from pdfeditor import background_update as bg, settings
from pdfeditor.update_service import UpdateError


class BackgroundTests(TestCase):
    def test_silent_install_requires_opt_in(self):
        data = {"last_automatic_update_check": 123}
        with patch.object(settings, "_load", side_effect=data.copy), patch.object(
                settings, "_save", side_effect=data.update):
            self.assertFalse(settings.silent_install_enabled())
            settings.set_silent_install_enabled(True)
            self.assertTrue(settings.silent_install_enabled())
            settings.set_silent_install_enabled(False)
            self.assertFalse(settings.silent_install_enabled())
            self.assertEqual(data["last_automatic_update_check"], 123)

    def setUp(self):
        directory = TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.path = Path(directory.name) / "Leaflet_Setup_1.42.0.exe"
        self.path.write_bytes(b"simulated installer")
        self.update = SimpleNamespace(version="1.42.0", asset=SimpleNamespace(
            name=self.path.name, sha256=hashlib.sha256(self.path.read_bytes()).hexdigest()))

    def test_silent_only_after_verification(self):
        with patch.object(bg, "installation_scope", return_value="/CURRENTUSER"), \
             patch.object(bg.subprocess, "Popen") as start:
            bg.install(self.path, self.update, "ko", "/CURRENTUSER")
            args = start.call_args.args[0]
            for switch in ("/CURRENTUSER", "/VERYSILENT", "/NORESTART", "/NOCLOSEAPPLICATIONS",
                           "/NORESTARTAPPLICATIONS", "/LANG=korean"):
                self.assertIn(switch, args)
            self.assertTrue(any(a.startswith("/LEAFLETPID=") for a in args))
            self.path.write_bytes(b"changed")
            with self.assertRaises(UpdateError):
                bg.install(self.path, self.update, "ko", "/CURRENTUSER")
            start.assert_called_once()

    def test_changed_scope_blocks_launch(self):
        with patch.object(bg, "installation_scope", return_value=None), \
             patch.object(bg.subprocess, "Popen") as start:
            with self.assertRaises(UpdateError):
                bg.install(self.path, self.update, "en", "/CURRENTUSER")
            start.assert_not_called()

    def test_source_tree_never_installs(self):
        with patch.object(bg.sys, "frozen", False, create=True):
            self.assertIsNone(bg.installation_scope())

    def test_due_while_running(self):
        with patch.object(settings, "_load", return_value={"last_automatic_update_check": 100}):
            self.assertAlmostEqual(settings.next_update_delay_ms(100+23*3600), 3600000, delta=1)
            self.assertEqual(settings.next_update_delay_ms(100+24*3600), 5000)

    def test_capture_failure_prevents_installation(self):
        state = SimpleNamespace(ready=(self.path, self.update, "en", "/CURRENTUSER"), busy=False)
        with patch("pdfeditor.update_session.capture", side_effect=OSError), \
             patch.object(bg, "install") as install:
            self.assertFalse(bg.BackgroundUpdate.on_close(state, object()))
            install.assert_not_called()

    @skipUnless(importlib.util.find_spec("PyQt5") is not None, "PyQt5 is required")
    def test_download_ready_before_install_and_cleanup(self):
        from PyQt5.QtCore import QCoreApplication
        from PyQt5.QtTest import QTest
        qt = QCoreApplication.instance() or QCoreApplication([])
        updater = bg.BackgroundUpdate(qt)
        client = SimpleNamespace(current_version="1.41.3", language="ko")
        root = self.path.parent
        def download(instance, update, cancel):
            path = instance._download_directory() / update.asset.name
            path.write_bytes(self.path.read_bytes())
            return path
        with patch.object(bg, "user_data_dir", return_value=str(root)), \
             patch.object(bg.GitHubUpdateService, "download", download), \
             patch.object(bg, "install") as launch, \
             patch("pdfeditor.update_session.capture", return_value=root / "session"):
            self.assertTrue(updater.start(client, self.update, "/CURRENTUSER"))
            for _ in range(200):
                if updater.ready:
                    break
                QTest.qWait(10)
            self.assertIsNotNone(updater.ready)
            self.assertEqual((root / "update-retry").read_text(), "1.41.3")
            launch.assert_not_called()
            path = updater.ready[0]
            self.assertTrue(updater.on_close(object()))
            launch.assert_called_once()
            self.assertFalse(updater.on_close(object()))
            bg.clean_staging("1.41.3")
            self.assertTrue(path.exists())
            bg.clean_staging("1.42.0")
            self.assertFalse(path.exists())


class NativeBackgroundUpdaterRuntimeTests(TestCase):
    def test_native_cpp_background_updater_runtime_suite(self):
        import os
        if os.name != "nt":
            self.skipTest("Windows native runtime test")
        from tests.test_native_runtime_regressions import run_native_self_test
        data = run_native_self_test("background_updater")
        self.assertTrue(data["ok"], data)
