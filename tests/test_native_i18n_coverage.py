"""Automated i18n coverage and regression tests for the native Qt shell, editor, and workers."""

import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET

import pymupdf


ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "native" / "qt_shell" / "src"
EN_TS = ROOT / "pdfeditor" / "catalogs" / "leaflet_en.ts"
EN_QM = ROOT / "pdfeditor" / "catalogs" / "leaflet_en.qm"
KO_TS = ROOT / "pdfeditor" / "catalogs" / "leaflet_ko.ts"
KO_QM = ROOT / "pdfeditor" / "catalogs" / "leaflet_ko.qm"
EDITOR_EXE = ROOT / "native" / "bin" / "qt_shell" / "leaflet-editor.exe"

HANGUL_RE = re.compile(r"[\uAC00-\uD7A3]")
PLACEHOLDER_RE = re.compile(r"%[1-9]")
BILINGUAL_START = "i18n-bilingual-block:start"
BILINGUAL_END = "i18n-bilingual-block:end"


def _unescape_cpp_str(raw: str) -> str:
    out = []
    i = 0
    n = len(raw)
    while i < n:
        if raw[i] == "\\" and i + 1 < n:
            nxt = raw[i + 1]
            if nxt == "n":
                out.append("\n")
            elif nxt == "r":
                out.append("\r")
            elif nxt == "t":
                out.append("\t")
            elif nxt == "\\":
                out.append("\\")
            elif nxt == '"':
                out.append('"')
            elif nxt == "'":
                out.append("'")
            else:
                out.append(nxt)
            i += 2
        else:
            out.append(raw[i])
            i += 1
    return "".join(out)


def _scan_cpp_literals(text: str) -> tuple[list[tuple[int, str]], list[str]]:
    """Return (hardcoded_korean_literals, trko_source_strings)."""
    norm = text.replace("\r\n", "\n")
    n = len(norm)
    i = 0
    line_no = 1
    in_bilingual = False
    hardcoded: list[tuple[int, str]] = []
    trko_strings: list[str] = []

    def advance(seg: str):
        nonlocal line_no
        line_no += seg.count("\n")

    def read_seq(start: int) -> tuple[int, str, list[str]]:
        p = start
        parts: list[str] = []
        while p < n:
            ws = p
            while p < n and norm[p] in " \t\r\n":
                p += 1
            if p < n and norm[p] == '"':
                q = p + 1
                while q < n:
                    if norm[q] == "\\" and q + 1 < n:
                        q += 2
                        continue
                    if norm[q] == '"':
                        break
                    q += 1
                parts.append(_unescape_cpp_str(norm[p + 1:q]))
                p = q + 1
            else:
                p = ws
                break
        return p, norm[start:p], parts

    while i < n:
        ch = norm[i]
        if ch == "/" and i + 1 < n and norm[i + 1] == "/":
            end = norm.find("\n", i)
            end = n if end < 0 else end
            comment = norm[i:end]
            if BILINGUAL_START in comment:
                in_bilingual = True
            elif BILINGUAL_END in comment:
                in_bilingual = False
            i = end
            continue
        if ch == "/" and i + 1 < n and norm[i + 1] == "*":
            end = norm.find("*/", i + 2)
            end = n if end < 0 else end + 2
            advance(norm[i:end])
            i = end
            continue
        if in_bilingual:
            nl = norm.find("\n", i)
            nl = n if nl < 0 else nl + 1
            advance(norm[i:nl])
            i = nl
            continue

        # trKo(...), QT_TRANSLATE_NOOP("LeafletKorean", ...), QCoreApplication::translate("LeafletKorean", ...)
        prefix_end = None
        if norm.startswith("trKo", i) and (i == 0 or not (norm[i - 1].isalnum() or norm[i - 1] == "_")):
            p = i + 4
            while p < n and norm[p] in " \t\r\n":
                p += 1
            if p < n and norm[p] == "(":
                prefix_end = p + 1
        elif norm.startswith("QT_TRANSLATE_NOOP", i) and (i == 0 or not (norm[i - 1].isalnum() or norm[i - 1] == "_")):
            p = i + len("QT_TRANSLATE_NOOP")
            while p < n and norm[p] in " \t\r\n":
                p += 1
            if p < n and norm[p] == "(":
                comma = norm.find(",", p + 1)
                if comma > 0 and "LeafletKorean" in norm[p + 1:comma]:
                    prefix_end = comma + 1
        elif norm.startswith("QCoreApplication::translate", i):
            p = i + len("QCoreApplication::translate")
            while p < n and norm[p] in " \t\r\n":
                p += 1
            if p < n and norm[p] == "(":
                comma = norm.find(",", p + 1)
                if comma > 0 and "LeafletKorean" in norm[p + 1:comma]:
                    prefix_end = comma + 1

        if prefix_end is not None:
            p = prefix_end
            while p < n and norm[p] in " \t\r\n":
                p += 1
            if norm.startswith("QStringLiteral", p):
                p += len("QStringLiteral")
                while p < n and norm[p] in " \t\r\n":
                    p += 1
                if p < n and norm[p] == "(":
                    p += 1
                while p < n and norm[p] in " \t\r\n":
                    p += 1
            if p < n and norm[p] == '"':
                end, seg, parts = read_seq(p)
                val = "".join(parts)
                if val:
                    trko_strings.append(val)
                advance(norm[i:end])
                i = end
                continue

        if ch == '"':
            end, seg, parts = read_seq(i)
            val = "".join(parts)
            if HANGUL_RE.search(val):
                hardcoded.append((line_no, val[:100]))
            advance(seg)
            i = end
            continue

        if ch == "\n":
            line_no += 1
        i += 1

    return hardcoded, trko_strings


def _load_ts(path: Path) -> dict[tuple[str, str], str]:
    tree = ET.parse(path)
    out: dict[tuple[str, str], str] = {}
    for ctx in tree.getroot().findall("context"):
        cname = ctx.findtext("name") or ""
        for msg in ctx.findall("message"):
            src = msg.findtext("source") or ""
            tr = msg.findtext("translation") or ""
            out[(cname, src)] = tr
    return out


class NativeI18nCoverageTests(unittest.TestCase):
    def test_no_hardcoded_korean_outside_trko(self):
        offenders: list[str] = []
        for path in sorted(SRC.rglob("*")):
            if path.suffix not in (".h", ".cpp") or path.name in ("i18n.h", "native_self_test.cpp"):
                continue
            hardcoded, _ = _scan_cpp_literals(path.read_text(encoding="utf-8"))
            rel = path.relative_to(ROOT)
            for ln, sample in hardcoded:
                offenders.append(f"{rel}:{ln}: {sample!r}")
        self.assertEqual(
            offenders,
            [],
            "Found Korean string literals not wrapped in trKo():\n" + "\n".join(offenders[:40]),
        )
        # Double-check line-by-line for any QStringLiteral containing Hangul outside bilingual blocks
        qsl_re = re.compile(r'QStringLiteral\s*\(\s*"((?:[^"\\]|\\.)*)"\s*\)')
        qsl_offenders: list[str] = []
        for path in sorted(SRC.rglob("*")):
            if path.suffix not in (".h", ".cpp") or path.name in ("i18n.h", "native_self_test.cpp"):
                continue
            in_bi = False
            for ln, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
                if BILINGUAL_START in line:
                    in_bi = True
                    continue
                if BILINGUAL_END in line:
                    in_bi = False
                    continue
                if in_bi or line.strip().startswith("//"):
                    continue
                for m in qsl_re.finditer(line):
                    if HANGUL_RE.search(m.group(1)):
                        qsl_offenders.append(f"{path.relative_to(ROOT)}:{ln}: {m.group(1)!r}")
        self.assertEqual(qsl_offenders, [], "Found raw Korean QStringLiteral:\n" + "\n".join(qsl_offenders))

    def test_all_trko_strings_translated_in_english_catalog(self):
        en_map = {s: t for (c, s), t in _load_ts(EN_TS).items() if c == "LeafletKorean"}
        missing: list[str] = []
        bad_trans: list[str] = []
        seen: set[str] = set()
        for path in sorted(SRC.rglob("*")):
            if path.suffix not in (".h", ".cpp") or path.name == "i18n.h":
                continue
            _, trko_list = _scan_cpp_literals(path.read_text(encoding="utf-8"))
            rel = path.relative_to(ROOT)
            for s in trko_list:
                if s in seen:
                    continue
                seen.add(s)
                if s not in en_map or not en_map[s].strip():
                    missing.append(f"{rel}: {s!r}")
                    continue
                t = en_map[s]
                if HANGUL_RE.search(t):
                    bad_trans.append(f"Hangul left in English translation for {s!r}: {t!r}")
                if sorted(PLACEHOLDER_RE.findall(s)) != sorted(PLACEHOLDER_RE.findall(t)):
                    bad_trans.append(f"Placeholder mismatch for {s!r} -> {t!r}")
        self.assertEqual(
            missing,
            [],
            "trKo strings missing from leaflet_en.ts:\n" + "\n".join(missing[:40]),
        )
        self.assertEqual(bad_trans, [], "\n".join(bad_trans[:40]))

    def test_no_english_error_leaks_in_editor_worker_and_ko_qt_dialogs_covered(self):
        editor_ops = (SRC / "editor_worker" / "editor_pdf_ops.cpp").read_text(encoding="utf-8")
        raw_en_fails = re.findall(r'fail\(\s*QStringLiteral\(\s*"[A-Za-z][^"]*"', editor_ops)
        self.assertEqual(raw_en_fails, [], f"Found raw English fail() messages: {raw_en_fails}")

        ko_map = _load_ts(KO_TS)
        for ctx in ("QPlatformTheme", "QDialogButtonBox", "QMessageBox"):
            for key in ("Yes", "No", "OK", "Cancel", "&Yes", "&No", "&OK", "&Cancel", "Save", "Close"):
                self.assertTrue(ko_map.get((ctx, key)), f"Missing ({ctx}, {key}) in leaflet_ko.ts")
        for key in ("Select Color", "&Basic colors", "&Custom colors", "&Add to Custom Colors", "&Pick Screen Color"):
            self.assertTrue(ko_map.get(("QColorDialog", key)), f"Missing QColorDialog:{key} in leaflet_ko.ts")
        for key in ("&Undo", "&Redo", "Cu&t", "&Copy", "&Paste", "Select All"):
            self.assertTrue(ko_map.get(("QLineEdit", key)), f"Missing QLineEdit:{key} in leaflet_ko.ts")

        self.assertTrue(EN_QM.is_file() and EN_QM.stat().st_size > 0)
        self.assertTrue(KO_QM.is_file() and KO_QM.stat().st_size > 0)

    @unittest.skipUnless(os.name == "nt", "Windows native worker test")
    def test_editor_worker_respects_ui_language_env(self):
        if not EDITOR_EXE.is_file():
            self.skipTest("leaflet-editor.exe is not built")
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "locked.pdf"
            out = Path(td) / "out.pdf"
            with pymupdf.open() as doc:
                doc.new_page(width=300, height=400).insert_text((30, 60), "Restricted")
                doc.save(src, encryption=pymupdf.PDF_ENCRYPT_AES_256,
                         user_pw="", owner_pw="owner", permissions=pymupdf.PDF_PERM_PRINT)

            req = json.dumps({
                "source": str(src),
                "output": str(out),
                "operations": [{"action": "rotate", "page": 0, "degrees": 90}],
            })

            env_ko = os.environ.copy()
            env_ko["SPDF_UI_LANGUAGE"] = "ko"
            p_ko = subprocess.run([str(EDITOR_EXE)], input=req, env=env_ko,
                                  text=True, capture_output=True, encoding="utf-8", timeout=20)
            self.assertNotEqual(p_ko.returncode, 0)
            err_ko = json.loads(p_ko.stdout).get("error", "")
            self.assertIn("소유자 암호", err_ko)
            self.assertIn("권한", err_ko)

            env_en = os.environ.copy()
            env_en["SPDF_UI_LANGUAGE"] = "en"
            p_en = subprocess.run([str(EDITOR_EXE)], input=req, env=env_en,
                                  text=True, capture_output=True, encoding="utf-8", timeout=20)
            self.assertNotEqual(p_en.returncode, 0)
            err_en = json.loads(p_en.stdout).get("error", "")
            self.assertTrue(err_en, p_en.stdout)
            self.assertIsNone(HANGUL_RE.search(err_en), f"Hangul leaked in EN worker error: {err_en!r}")
            self.assertIn("Owner-password", err_en)


if __name__ == "__main__":
    unittest.main()
