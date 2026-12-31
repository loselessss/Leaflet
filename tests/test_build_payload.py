"""Tests for the pure-native release staging layout (no PyInstaller)."""
from hashlib import sha256
from pathlib import Path
import tempfile
import unittest

from tools.build.prepare_ocr_models import MODELS as OCR_MODEL_CHECKSUMS
from tools.build.stage_release import (
    MSVC_REQUIRED_DLLS, NATIVE_REQUIRED, stage_release,
)


def _fake_legal_writer(target, *, root=None):
    target = Path(target)
    target.mkdir(parents=True, exist_ok=True)
    (target / "build-environment.json").write_text("{}", encoding="utf-8")


class PureNativeStageTests(unittest.TestCase):
    def _make_fixtures(self, base):
        qt_dir = base / "qt_shell"
        (qt_dir / "ocr" / "models").mkdir(parents=True)
        (qt_dir / "platforms").mkdir(parents=True)
        (qt_dir / "platforms" / "qwindows.dll").write_bytes(b"qwindows")
        for name in ("leaflet-qt.exe", "leaflet-editor.exe", "Qt6Core.dll", "Qt6Widgets.dll", "mupdfcpp64.dll"):
            (qt_dir / name).write_bytes(b"bin")
        (qt_dir / "ocr" / "leaflet-ocr.exe").write_bytes(b"ocr")
        (qt_dir / "ocr" / "onnxruntime.dll").write_bytes(b"ort")
        (qt_dir / "ocr" / "onnxruntime_providers_shared.dll").write_bytes(b"ort-shared")
        (qt_dir / "ocr" / "Qt6Core.dll").write_bytes(b"should-not-be-copied")
        (qt_dir / "ocr" / "mupdfcpp64.dll").write_bytes(b"should-not-be-copied")

        native_bin = base / "native_bin"
        native_bin.mkdir()
        for name in NATIVE_REQUIRED:
            (native_bin / name).write_bytes(b"native")

        runtime_dir = base / "system32"
        runtime_dir.mkdir()
        for name in MSVC_REQUIRED_DLLS:
            (runtime_dir / name).write_bytes(b"crt")

        root = base / "repo"
        (root / "assets").mkdir(parents=True)
        (root / "assets" / "spdf.ico").write_bytes(b"ico")
        (root / "LICENSE").write_text("MIT", encoding="utf-8")
        (root / "licenses").mkdir(parents=True)
        (root / "licenses" / "LICENSES.md").write_text("Notices", encoding="utf-8")
        (root / "licenses" / "AGPL-3.0.txt").write_text("AGPL", encoding="utf-8")
        (root / "docs" / "development").mkdir(parents=True)
        (root / "docs" / "development" / "SOURCE_CODE.md").write_text("Source", encoding="utf-8")
        (root / "build" / "ocr-models").mkdir(parents=True)
        return root, qt_dir, native_bin, runtime_dir

    def test_stages_unified_layout_and_shares_mupdf_dll(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            root, qt_dir, native_bin, runtime_dir = self._make_fixtures(base)
            fake_checksums = {}
            for rel in OCR_MODEL_CHECKSUMS:
                name = Path(rel).name
                payload = ("model-" + name).encode("utf-8")
                (root / "build" / "ocr-models" / name).write_bytes(payload)
                fake_checksums[rel] = sha256(payload).hexdigest()

            from unittest.mock import patch
            with patch("tools.build.stage_release.OCR_MODEL_CHECKSUMS", fake_checksums):
                out = stage_release(
                    root=root,
                    output_root=base / "dist",
                    qt_dir=qt_dir,
                    native_bin=native_bin,
                    runtime_dir=runtime_dir,
                    legal_writer=_fake_legal_writer,
                )

            self.assertTrue((out / "Leaflet.exe").is_file())
            self.assertTrue((out / "leaflet-editor.exe").is_file())
            self.assertTrue((out / "mupdfcpp64.dll").is_file())
            self.assertTrue((out / "ocr" / "leaflet-ocr.exe").is_file())
            self.assertTrue((out / "ocr" / "onnxruntime.dll").is_file())
            # Must share ../Qt6Core.dll and ../mupdfcpp64.dll instead of duplicating them inside ocr/
            self.assertFalse((out / "ocr" / "Qt6Core.dll").exists())
            self.assertFalse((out / "ocr" / "mupdfcpp64.dll").exists())
            self.assertFalse((base / "dist" / "Leaflet-ocr").exists())
            self.assertTrue((out / "_internal" / "LICENSES.md").is_file())
            self.assertTrue((out / "_internal" / "SOURCE_CODE.md").is_file())
            self.assertTrue((out / "_internal" / "licenses" / "AGPL-3.0.txt").is_file())
            self.assertFalse((out / "_internal" / "licenses" / "LICENSES.md").exists())
            for name in MSVC_REQUIRED_DLLS:
                self.assertTrue((out / name).is_file())
                self.assertTrue((out / "ocr" / name).is_file())
                self.assertTrue((out / "_internal" / "native" / name).is_file())

    def test_rejects_corrupted_ocr_model_checksum(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            root, qt_dir, native_bin, runtime_dir = self._make_fixtures(base)
            for rel in OCR_MODEL_CHECKSUMS:
                (root / "build" / "ocr-models" / Path(rel).name).write_bytes(b"corrupted")
            with self.assertRaisesRegex(ValueError, "checksum"):
                stage_release(
                    root=root,
                    output_root=base / "dist",
                    qt_dir=qt_dir,
                    native_bin=native_bin,
                    runtime_dir=runtime_dir,
                    legal_writer=_fake_legal_writer,
                )

    def test_fix_ninja_deps_prefix_preserves_raw_bytes(self):
        from tools.build.fix_ninja_deps_prefix import (
            extract_showincludes_prefix, patch_rules_ninja,
        )
        for sample, expected in (
            (b"Note: including file: C:\\Program Files\\stddef.h\r\n", b"Note: including file: "),
            (b"\xc2\xfc\xb0\xed: \xc6\xf7\xc7\xd4 \xc6\xc4\xc0\xcf:  C:\\Include\\stddef.h\r\n",
             b"\xc2\xfc\xb0\xed: \xc6\xf7\xc7\xd4 \xc6\xc4\xc0\xcf: "),
            ("참고: 포함 파일: C:/SDK/stddef.h\n".encode("utf-8"),
             "참고: 포함 파일: ".encode("utf-8")),
        ):
            self.assertEqual(extract_showincludes_prefix(sample), expected)

        with tempfile.TemporaryDirectory() as tmp:
            rules = Path(tmp) / "rules.ninja"
            rules.write_bytes(b"# header\r\nmsvc_deps_prefix = broken\r\nrule CXX\r\n")
            cp949_prefix = b"\xc2\xfc\xb0\xed: \xc6\xf7\xc7\xd4 \xc6\xc4\xc0\xcf: "
            self.assertTrue(patch_rules_ninja(rules, cp949_prefix))
            self.assertIn(b"msvc_deps_prefix = " + cp949_prefix + b"\r\n", rules.read_bytes())
            self.assertFalse(patch_rules_ninja(rules, cp949_prefix))


if __name__ == "__main__":
    unittest.main()
