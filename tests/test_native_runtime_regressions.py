"""Real native C++ runtime regression tests for Leaflet Qt 6 shell, editor, and OCR workers."""

from __future__ import annotations

import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

import pymupdf


ROOT = Path(__file__).resolve().parents[1]
QT_SHELL_EXE = ROOT / "native" / "bin" / "qt_shell" / "leaflet-qt.exe"
EDITOR_EXE = ROOT / "native" / "bin" / "qt_shell" / "leaflet-editor.exe"
OCR_EXE = ROOT / "native" / "bin" / "qt_shell" / "ocr" / "leaflet-ocr.exe"


def run_native_self_test(
    suite: str,
    extra_args: list[str] | tuple[str, ...] = (),
    extra_flags: list[str] | tuple[str, ...] = (),
    env_extra: dict[str, str] | None = None,
    timeout: int = 60,
) -> dict:
    if not QT_SHELL_EXE.is_file():
        raise unittest.SkipTest("leaflet-qt.exe not built")
    with tempfile.TemporaryDirectory() as td:
        td_path = Path(td)
        env = os.environ.copy()
        env["LEAFLET_SMOKE_SETTINGS"] = str(td_path / "settings.json")
        env["LOCALAPPDATA"] = str(td_path / "localappdata")
        if env_extra:
            env.update(env_extra)
        cmd = [str(QT_SHELL_EXE), *extra_flags, "--self-test", suite, *extra_args]
        proc = subprocess.run(
            cmd,
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=timeout,
            check=False,
        )
        stdout = proc.stdout.decode("utf-8", "replace").strip()
        stderr = proc.stderr.decode("utf-8", "replace").strip()
        if not stdout:
            raise AssertionError(
                f"--self-test {suite} produced no stdout (rc={proc.returncode}, stderr={stderr})"
            )
        last_line = stdout.splitlines()[-1]
        data = json.loads(last_line)
        if proc.returncode != 0 or not data.get("ok"):
            raise AssertionError(
                f"--self-test {suite} failed (rc={proc.returncode}): "
                f"{json.dumps(data, ensure_ascii=False, indent=2)} stderr={stderr}"
            )
        return data


def _make_pdf(path: Path, text: str, pages: int = 1) -> Path:
    with pymupdf.open() as doc:
        for i in range(pages):
            page = doc.new_page(width=420, height=580)
            page.insert_text((48, 80), f"{text} Page {i + 1}", fontsize=14)
        doc.save(str(path))
    return path


def _make_restricted_pdf(path: Path, user_pw: str = "", owner_pw: str = "owner456") -> Path:
    with pymupdf.open() as doc:
        page = doc.new_page(width=420, height=580)
        page.insert_text((48, 80), "Restricted confidential text", fontsize=14)
        # Deny copy & modify & print.
        perms = int(pymupdf.PDF_PERM_ACCESSIBILITY)
        doc.save(
            str(path),
            encryption=pymupdf.PDF_ENCRYPT_AES_256,
            user_pw=user_pw,
            owner_pw=owner_pw,
            permissions=perms,
        )
    return path


def _run_editor_worker(payload: dict, timeout: int = 60) -> tuple[int, dict]:
    proc = subprocess.run(
        [str(EDITOR_EXE)],
        input=json.dumps(payload).encode("utf-8"),
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=timeout,
        check=False,
    )
    out = proc.stdout.decode("utf-8", "replace").strip()
    data = json.loads(out) if out else {}
    return proc.returncode, data


@unittest.skipUnless(os.name == "nt", "Windows native runtime regression tests")
class NativeRuntimeRegressionTests(unittest.TestCase):
    def test_native_updater_runtime(self) -> None:
        data = run_native_self_test("updater")
        self.assertTrue(data["checks"]["prefers_leaflet_asset"])
        self.assertTrue(data["checks"]["rejects_untrusted_asset"])
        self.assertTrue(data["checks"]["sha256_tampered"])

    def test_native_background_updater_runtime(self) -> None:
        data = run_native_self_test("background_updater")
        self.assertTrue(data["checks"]["keeps_newer_staged"])
        self.assertTrue(data["checks"]["cleans_installed_staged"])
        self.assertTrue(data["checks"]["silent_refuses_bad_sha"])

    def test_native_settings_and_disk_cache_256_512_roundtrip(self) -> None:
        data = run_native_self_test("settings")
        self.assertTrue(data["checks"]["disk_cache_256"])
        self.assertTrue(data["checks"]["disk_cache_512"])
        self.assertTrue(data["checks"]["disk_cache_rejects_invalid"])
        self.assertTrue(data["checks"]["cal_clamp_and_norm"])
        self.assertTrue(data["checks"]["rulers_grid_on"])
        self.assertTrue(data["checks"]["session_roundtrip"])

    def test_native_raster_pool_concurrent_and_shutdown_under_load(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            pdf = _make_pdf(Path(td) / "pool.pdf", "Pool", pages=6)
            data = run_native_self_test("raster_pool", [str(pdf)])
            self.assertTrue(data["checks"]["all_6_completed"])
            self.assertTrue(data["checks"]["all_6_valid_images"])
            self.assertTrue(data["checks"]["precancelled_skipped"])
            self.assertTrue(data["checks"]["shutdown_under_load_fast"])

    def test_native_embedded_mode_blocks_home_tools_and_updater(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            pdf = _make_pdf(Path(td) / "embedded.pdf", "Embedded", pages=1)
            data = run_native_self_test("embedded_mode", [str(pdf)], extra_flags=["--embedded"])
            self.assertTrue(data["checks"]["updater_disabled"])
            self.assertTrue(data["checks"]["editor_blocked"])
            self.assertTrue(data["checks"]["home_editor_hidden"])
            self.assertTrue(data["checks"]["embedded_does_not_write_settings"])

    def test_native_runtime_core_scenarios(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            pdf1 = _make_pdf(td_path / "scenario_one.pdf", "Alpha", pages=2)
            pdf2 = _make_pdf(td_path / "한글문서_ipc.pdf", "Beta", pages=1)
            restricted = _make_restricted_pdf(td_path / "restricted.pdf", user_pw="", owner_pw="owner456")
            data = run_native_self_test(
                "runtime_scenarios",
                [str(pdf1), str(pdf2), str(restricted)],
            )
            for key in (
                "stamp_canvas_placed",
                "unsaved_annot_created",
                "inplace_edit_writes_display_path",
                "unsaved_annot_preserved",
                "restricted_blocks_copy",
                "restricted_blocks_print",
                "ipc_fragmented_unicode_opened_2_tabs",
                "tab_closed_to_1",
                "tab_reopened_to_2",
                "dpi_calibration_distinct",
                "actual_size_follows_calibration",
                "wm_dpichanged_not_swallowed",
            ):
                self.assertTrue(data["checks"].get(key), f"Missing/failed check: {key} in {data}")

    def test_native_encrypted_pdf_editor_and_tools_permissions(self) -> None:
        if not EDITOR_EXE.is_file():
            self.skipTest("leaflet-editor.exe not built")
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            enc = _make_restricted_pdf(td_path / "enc.pdf", user_pw="user123", owner_pw="owner456")
            plain = _make_pdf(td_path / "plain.pdf", "Plain", pages=1)
            out_ok = td_path / "out_owner.pdf"
            out_merged = td_path / "merged.pdf"
            out_txt = td_path / "out.txt"
            out_imgs = td_path / "imgs"

            # 1. Edit without password fails.
            rc, data = _run_editor_worker({
                "source": str(enc),
                "output": str(out_ok),
                "operations": [{"action": "bookmark", "page": 0, "text": "NoPw"}],
            })
            self.assertNotEqual(rc, 0, data)

            # 2. Edit with user password fails (modify denied).
            rc, data = _run_editor_worker({
                "source": str(enc),
                "password": "user123",
                "output": str(out_ok),
                "operations": [{"action": "bookmark", "page": 0, "text": "UserPw"}],
            })
            self.assertNotEqual(rc, 0, data)

            # 3. export_text & extract_images with user password fail (copy denied).
            rc, data = _run_editor_worker({
                "tool": "export_text",
                "source": str(enc),
                "password": "user123",
                "output": str(out_txt),
                "format": "txt",
                "pages": [0],
            })
            self.assertNotEqual(rc, 0, data)

            rc, data = _run_editor_worker({
                "tool": "extract_images",
                "source": str(enc),
                "password": "user123",
                "output_dir": str(out_imgs),
                "pages": [0],
            })
            self.assertNotEqual(rc, 0, data)

            # 4. Edit with owner password succeeds.
            rc, data = _run_editor_worker({
                "source": str(enc),
                "password": "owner456",
                "output": str(out_ok),
                "operations": [{"action": "bookmark", "page": 0, "text": "OwnerPw"}],
            })
            self.assertEqual(rc, 0, data)
            self.assertTrue(out_ok.is_file())

            # 5. Merge with passwords map succeeds.
            rc, data = _run_editor_worker({
                "tool": "merge",
                "files": [str(plain), str(enc)],
                "passwords": {str(enc): "owner456"},
                "output": str(out_merged),
            })
            self.assertEqual(rc, 0, data)
            with pymupdf.open(str(out_merged)) as merged:
                self.assertEqual(len(merged), 2)

    def test_native_ocr_worker_english_translation_runtime(self) -> None:
        if not OCR_EXE.is_file():
            self.skipTest("leaflet-ocr.exe not built")
        hangul = re.compile(r"[\uac00-\ud7a3]")
        env = os.environ.copy()
        env["SPDF_UI_LANGUAGE"] = "en"

        # (a) Unsupported engine error must be in English.
        proc = subprocess.run(
            [str(OCR_EXE)],
            input=json.dumps({"engine": "paddleocr_vl", "pages": [0]}).encode("utf-8"),
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=30,
            check=False,
        )
        msg_a = json.loads(proc.stdout.decode("utf-8").splitlines()[-1]).get("message", "")
        self.assertTrue(msg_a)
        self.assertIsNone(hangul.search(msg_a), f"Expected English OCR error, got: {msg_a}")

        # (b) Encrypted PDF without password must be in English.
        with tempfile.TemporaryDirectory() as td:
            enc = _make_restricted_pdf(Path(td) / "enc_ocr.pdf", user_pw="secret", owner_pw="owner")
            proc = subprocess.run(
                [str(OCR_EXE)],
                input=json.dumps({
                    "engine": "rapidocr",
                    "path": str(enc),
                    "pages": [0],
                }).encode("utf-8"),
                env=env,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                timeout=30,
                check=False,
            )
            msg_b = json.loads(proc.stdout.decode("utf-8").splitlines()[-1]).get("message", "")
            self.assertTrue(msg_b)
            self.assertIsNone(hangul.search(msg_b), f"Expected English OCR error, got: {msg_b}")


if __name__ == "__main__":
    unittest.main()
