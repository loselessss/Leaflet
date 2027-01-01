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
        if os.environ.get("LEAFLET_STRICT_NATIVE_TESTS") == "1":
            raise AssertionError("leaflet-qt.exe not built (required under --strict-native)")
        raise unittest.SkipTest("leaflet-qt.exe not built")
    with tempfile.TemporaryDirectory() as td:
        td_path = Path(td)
        env = os.environ.copy()
        if (
            env.get("QT_QPA_PLATFORM", "").lower() == "offscreen"
            and not (QT_SHELL_EXE.parent / "platforms" / "qoffscreen.dll").is_file()
        ):
            env.pop("QT_QPA_PLATFORM", None)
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
        self.assertTrue(data["checks"]["session_clean_shutdown_false_roundtrip"])
        self.assertTrue(data["checks"]["session_restore_mode_default"])
        self.assertTrue(data["checks"]["session_restore_mode_roundtrip"])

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

    def test_3_2_advanced_annotations_and_summary_export_runtime(self) -> None:
        if not EDITOR_EXE.is_file():
            self.skipTest("leaflet-editor.exe not built")
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            src = td_path / "annot_src.pdf"
            out_pdf = td_path / "annot_out.pdf"
            out_md = td_path / "summary.md"
            out_txt = td_path / "summary.txt"

            with pymupdf.open() as doc:
                page = doc.new_page(width=420, height=580)
                page.insert_text((48, 80), "Hello Leaflet 3.2 annotation test", fontsize=14)
                doc.save(str(src))

            with pymupdf.open(str(src)) as doc:
                hits = doc[0].search_for("Leaflet 3.2")
                self.assertTrue(hits)
                hr = hits[0]
                rect_list = [float(hr.x0), float(hr.y0), float(hr.x1), float(hr.y1)]

            rc, data = _run_editor_worker({
                "source": str(src),
                "output": str(out_pdf),
                "operations": [
                    {"action": "highlight", "page": 0, "rects": [rect_list]},
                    {"action": "underline", "page": 0, "rects": [rect_list]},
                    {"action": "strikeout", "page": 0, "rects": [rect_list]},
                    {
                        "action": "annot_rect",
                        "page": 0,
                        "rect": [40, 120, 180, 190],
                        "contents": "Box note",
                    },
                    {
                        "action": "annot_arrow",
                        "page": 0,
                        "x0": 60,
                        "y0": 220,
                        "x1": 210,
                        "y1": 260,
                        "contents": "Arrow note",
                    },
                    {
                        "action": "annot_ink",
                        "page": 0,
                        "strokes": [[[50, 300], [90, 320], [140, 305]]],
                    },
                ],
            })
            self.assertEqual(rc, 0, data)
            self.assertTrue(out_pdf.is_file())

            with pymupdf.open(str(out_pdf)) as doc:
                types = {a.type[1] for a in doc[0].annots()}
            self.assertTrue(
                {"Highlight", "Underline", "StrikeOut", "Square", "Line", "Ink"}.issubset(types),
                f"Missing annotation subtypes: {sorted(types)}",
            )

            rc_md, data_md = _run_editor_worker({
                "tool": "export_annotations",
                "source": str(out_pdf),
                "output": str(out_md),
                "format": "md",
                "title": "AnnotTest",
            })
            self.assertEqual(rc_md, 0, data_md)
            self.assertEqual(data_md.get("count"), 6)
            md_text = out_md.read_text(encoding="utf-8")
            self.assertIn("Leaflet", md_text)
            self.assertIn("Box note", md_text)
            self.assertIn("Arrow note", md_text)

            rc_txt, data_txt = _run_editor_worker({
                "tool": "export_annotations",
                "source": str(out_pdf),
                "output": str(out_txt),
                "format": "txt",
                "title": "AnnotTest",
            })
            self.assertEqual(rc_txt, 0, data_txt)
            self.assertEqual(data_txt.get("count"), 6)
            txt_text = out_txt.read_text(encoding="utf-8")
            self.assertIn("Leaflet", txt_text)
            self.assertIn("Box note", txt_text)
            self.assertIn("Arrow note", txt_text)

    def test_3_2_security_aes256_encrypt_decrypt_and_sanitize_runtime(self) -> None:
        if not EDITOR_EXE.is_file():
            self.skipTest("leaflet-editor.exe not built")
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            src = td_path / "sec_src.pdf"
            enc = td_path / "sec_enc.pdf"
            dec = td_path / "sec_dec.pdf"
            san = td_path / "sec_san.pdf"

            with pymupdf.open() as doc:
                page = doc.new_page(width=420, height=580)
                page.insert_text((48, 80), "Confidential Leaflet content", fontsize=14)
                page.add_text_annot((60, 140), "Secret review note")
                doc.set_metadata({"title": "Secret Title", "author": "Secret Author"})
                doc.set_xml_metadata(
                    "<x:xmpmeta xmlns:x='adobe:ns:meta/'>"
                    "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'/>"
                    "</x:xmpmeta>"
                )
                doc.save(str(src))

            rc_e, data_e = _run_editor_worker({
                "tool": "set_security",
                "action": "encrypt",
                "source": str(src),
                "output": str(enc),
                "user_password": "userpw32",
                "owner_password": "ownerpw32",
                "allow_print": True,
                "allow_copy": False,
                "allow_modify": False,
                "allow_annotate": False,
            })
            self.assertEqual(rc_e, 0, data_e)
            self.assertTrue(data_e.get("encrypted"))

            with pymupdf.open(str(enc)) as doc:
                self.assertTrue(doc.needs_pass)
                self.assertTrue(doc.is_encrypted)
                self.assertGreater(doc.authenticate("userpw32"), 0)
                self.assertEqual(doc.permissions & pymupdf.PDF_PERM_COPY, 0)
                self.assertEqual(doc.permissions & pymupdf.PDF_PERM_MODIFY, 0)
                self.assertEqual(doc.permissions & pymupdf.PDF_PERM_ANNOTATE, 0)
                self.assertNotEqual(doc.permissions & pymupdf.PDF_PERM_PRINT, 0)
                # Owner password grants full permissions (bitmask includes owner auth).
                self.assertGreaterEqual(doc.authenticate("ownerpw32"), 4)

            rc_d, data_d = _run_editor_worker({
                "tool": "set_security",
                "action": "decrypt",
                "source": str(enc),
                "output": str(dec),
                "password": "ownerpw32",
            })
            self.assertEqual(rc_d, 0, data_d)
            self.assertFalse(data_d.get("encrypted"))

            with pymupdf.open(str(dec)) as doc:
                self.assertFalse(doc.needs_pass)
                self.assertFalse(doc.is_encrypted)

            # Save As worker path: combine metadata removal + AES-256 encrypt
            sa_enc = td_path / "saveas_enc.pdf"
            sa_img_enc = td_path / "saveas_img_enc.pdf"
            sa_dec = td_path / "saveas_dec.pdf"
            rc_sa_e, data_sa_e = _run_editor_worker({
                "source": str(src),
                "output": str(sa_enc),
                "operations": [],
                "remove_metadata": True,
                "security_action": "encrypt",
                "user_password": "sapw",
                "owner_password": "saown",
                "allow_print": True,
                "allow_copy": False,
                "allow_modify": False,
                "allow_annotate": False,
            })
            self.assertEqual(rc_sa_e, 0, data_sa_e)
            self.assertTrue(data_sa_e.get("encrypted"))
            with pymupdf.open(str(sa_enc)) as doc:
                self.assertTrue(doc.needs_pass)
                self.assertGreater(doc.authenticate("sapw"), 0)
                self.assertEqual(doc.permissions & pymupdf.PDF_PERM_COPY, 0)
                self.assertEqual((doc.metadata or {}).get("title") or "", "")

            # Save As worker path: combine Image PDF (rasterize_dpi) + AES-256 encrypt
            rc_sa_ie, data_sa_ie = _run_editor_worker({
                "source": str(src),
                "output": str(sa_img_enc),
                "operations": [],
                "rasterize_dpi": 150,
                "security_action": "encrypt",
                "user_password": "imgpw",
                "owner_password": "imgown",
                "allow_print": False,
                "allow_copy": False,
                "allow_modify": False,
                "allow_annotate": False,
            })
            self.assertEqual(rc_sa_ie, 0, data_sa_ie)
            self.assertTrue(data_sa_ie.get("encrypted"))
            self.assertTrue(data_sa_ie.get("rasterized"))
            with pymupdf.open(str(sa_img_enc)) as doc:
                self.assertTrue(doc.needs_pass)
                self.assertGreater(doc.authenticate("imgpw"), 0)
                self.assertEqual(doc.permissions & pymupdf.PDF_PERM_PRINT, 0)

            # Save As worker path: decrypt encrypted PDF
            rc_sa_d, data_sa_d = _run_editor_worker({
                "source": str(sa_enc),
                "output": str(sa_dec),
                "password": "saown",
                "operations": [],
                "security_action": "decrypt",
            })
            self.assertEqual(rc_sa_d, 0, data_sa_d)
            self.assertFalse(data_sa_d.get("encrypted"))
            with pymupdf.open(str(sa_dec)) as doc:
                self.assertFalse(doc.needs_pass)
                self.assertFalse(doc.is_encrypted)

            rc_s, data_s = _run_editor_worker({
                "tool": "sanitize",
                "source": str(src),
                "output": str(san),
                "remove_metadata": True,
                "remove_editing_data": True,
                "remove_annotations": True,
                "remove_attachments_scripts": True,
            })
            self.assertEqual(rc_s, 0, data_s)
            self.assertEqual(data_s.get("removed_annotations"), 1)

            with pymupdf.open(str(san)) as doc:
                meta = doc.metadata or {}
                self.assertEqual((meta.get("title") or "").strip(), "")
                self.assertEqual((meta.get("author") or "").strip(), "")
                self.assertEqual(list(doc[0].annots()), [])

    def test_native_ui_runtime_presentation_ribbon_inplace_hittest_i18n(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            pdf1 = _make_pdf(Path(td) / "ui1.pdf", "UI Runtime One", pages=2)
            pdf2 = _make_pdf(Path(td) / "ui2.pdf", "UI Runtime Two", pages=1)
            data = run_native_self_test("ui_runtime", [str(pdf1), str(pdf2)], timeout=90)
            for key, passed in data["checks"].items():
                self.assertTrue(passed, f"ui_runtime check failed: {key} -> {data}")


if __name__ == "__main__":
    unittest.main()
