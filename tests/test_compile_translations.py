import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

from tools.build.compile_translations import CATALOGS, compile_catalogs


class CatalogBuildTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        for source in CATALOGS.glob("leaflet_*.ts"):
            shutil.copyfile(source, self.root / source.name)
        self.en = self.root / "leaflet_en.qm"
        self.ko = self.root / "leaflet_ko.qm"

    def test_incremental_and_release(self):
        compile_catalogs(directory=self.root, changed_only=True)
        self.assertTrue(self.en.stat().st_size and self.ko.stat().st_size)
        with patch("tools.build.compile_translations._lrelease", side_effect=AssertionError):
            compile_catalogs(directory=self.root, changed_only=True)
        os.utime(self.ko, (1, 1))
        os.utime(self.en, (2, 2))
        os.utime(self.en.with_suffix(".ts"), (1, 1))
        compile_catalogs(directory=self.root, changed_only=True)
        self.assertEqual(self.en.stat().st_mtime, 2)
        self.assertGreater(self.ko.stat().st_mtime, 1)
        compile_catalogs(directory=self.root)
        self.assertGreater(self.en.stat().st_mtime, 2)

    def test_invalid_source_preserves_last_build(self):
        self.en.write_bytes(b"previous")
        self.ko.with_suffix(".ts").write_text("<broken>", encoding="utf8")
        with self.assertRaises(subprocess.CalledProcessError):
            compile_catalogs(directory=self.root)
        self.assertEqual(self.en.read_bytes(), b"previous")
