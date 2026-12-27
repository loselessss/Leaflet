"""Isolated crash-guard tests for native C ABI exports, real PDFs, and real executables."""

import base64
import ctypes
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

import pymupdf


ROOT = Path(__file__).resolve().parents[1]
DEFAULT_BRIDGE_DLL = ROOT / "native" / "bin" / "leaflet_mupdf_path.dll"
QT_SHELL_EXE = ROOT / "native" / "bin" / "qt_shell" / "leaflet-qt.exe"
EDITOR_EXE = ROOT / "native" / "bin" / "qt_shell" / "leaflet-editor.exe"

def _make_png_2x2_b64() -> str:
    pix = pymupdf.Pixmap(pymupdf.csRGB, pymupdf.IRect(0, 0, 2, 2), True)
    pix.clear_with(200)
    return base64.b64encode(pix.tobytes("png")).decode("ascii")


_PNG_2X2_B64 = _make_png_2x2_b64()

# Executed in an isolated child process (without importing pymupdf, so PyMuPDF's
# Python warning callback cannot collide with GIL-free ctypes calls) so native
# access violations / ASan aborts never kill the unittest runner.
_DLL_PROBE_SCRIPT = r"""
import ctypes
import json
import os
import sys
from pathlib import Path

if os.name == "nt":
    # Suppress blocking crash dialogs in child probe processes.
    ctypes.windll.kernel32.SetErrorMode(0x0001 | 0x0002 | 0x8000)

dll_path = Path(sys.argv[1]).resolve()
mupdf_dir = Path(sys.argv[2]).resolve()
pdf_path = Path(sys.argv[3]).resolve()
mode = sys.argv[4]
password = sys.argv[5] if len(sys.argv) > 5 else ""

os.add_dll_directory(str(mupdf_dir))
os.add_dll_directory(str(dll_path.parent))

step = f"load:{dll_path.name}"
def mark(name):
    global step
    step = name
    print(f"STEP:{name}", file=sys.stderr, flush=True)

dll = ctypes.CDLL(str(dll_path))
dll.leaflet_pdf_free.argtypes = [ctypes.c_void_p]
dll.leaflet_pdf_is_encrypted.argtypes = [ctypes.c_char_p]
dll.leaflet_pdf_is_encrypted.restype = ctypes.c_int
dll.leaflet_pdf_authenticate.argtypes = [ctypes.c_char_p, ctypes.c_char_p]
dll.leaflet_pdf_authenticate.restype = ctypes.c_int
dll.leaflet_pdf_has_permission.argtypes = [ctypes.c_char_p, ctypes.c_int]
dll.leaflet_pdf_has_permission.restype = ctypes.c_int
dll.leaflet_pdf_inspect.argtypes = [
    ctypes.c_char_p, ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_double),
    ctypes.c_int, ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int),
]
dll.leaflet_pdf_inspect.restype = ctypes.c_int
dll.leaflet_pdf_render_bgra.argtypes = [
    ctypes.c_char_p, ctypes.c_int, ctypes.c_float, ctypes.c_int,
    ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int),
    ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_void_p),
]
dll.leaflet_pdf_render_bgra.restype = ctypes.c_int
dll.leaflet_pdf_render_overprint_bgra.argtypes = dll.leaflet_pdf_render_bgra.argtypes
dll.leaflet_pdf_render_overprint_bgra.restype = ctypes.c_int
dll.leaflet_pdf_render_clip_bgra.argtypes = [
    ctypes.c_char_p, ctypes.c_int, ctypes.c_float,
    ctypes.c_float, ctypes.c_float, ctypes.c_float, ctypes.c_float,
    ctypes.c_int, ctypes.POINTER(ctypes.c_float),
    ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int),
    ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_void_p),
]
dll.leaflet_pdf_render_clip_bgra.restype = ctypes.c_int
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
dll.leaflet_pdf_select_text.argtypes = [
    ctypes.c_char_p, ctypes.c_int, ctypes.c_float, ctypes.c_float,
    ctypes.c_float, ctypes.c_float, ctypes.POINTER(ctypes.c_float),
    ctypes.c_int, ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_void_p),
]
dll.leaflet_pdf_select_text.restype = ctypes.c_int
dll.leaflet_pdf_word_at.argtypes = [
    ctypes.c_char_p, ctypes.c_int, ctypes.c_float, ctypes.c_float,
    ctypes.POINTER(ctypes.c_float), ctypes.POINTER(ctypes.c_void_p),
]
dll.leaflet_pdf_word_at.restype = ctypes.c_int
dll.leaflet_pdf_reading_order_text.argtypes = [
    ctypes.c_char_p, ctypes.c_int, ctypes.c_float, ctypes.c_float,
    ctypes.c_float, ctypes.c_float, ctypes.POINTER(ctypes.c_void_p),
]
dll.leaflet_pdf_reading_order_text.restype = ctypes.c_int
dll.leaflet_pdf_page_links.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.POINTER(ctypes.c_void_p)]
dll.leaflet_pdf_page_links.restype = ctypes.c_int
dll.leaflet_pdf_page_annots.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.POINTER(ctypes.c_void_p)]
dll.leaflet_pdf_page_annots.restype = ctypes.c_int
dll.leaflet_pdf_outline.argtypes = [ctypes.c_char_p, ctypes.POINTER(ctypes.c_void_p)]
dll.leaflet_pdf_outline.restype = ctypes.c_int
dll.leaflet_pdf_luminosity_lut.argtypes = [
    ctypes.c_int, ctypes.POINTER(ctypes.c_void_p), ctypes.POINTER(ctypes.c_int),
]
dll.leaflet_pdf_luminosity_lut.restype = ctypes.c_int

def free_if(ptr):
    if ptr.value:
        dll.leaflet_pdf_free(ptr)
        ptr.value = None

pbytes = str(pdf_path).encode("utf-8")

if mode == "lut":
    mark("luminosity_lut")
    out_ptr = ctypes.c_void_p()
    out_sz = ctypes.c_int(0)
    ok = dll.leaflet_pdf_luminosity_lut(17, ctypes.byref(out_ptr), ctypes.byref(out_sz))
    free_if(out_ptr)
    assert ok == 1 and out_sz.value > 0
    print(json.dumps({"ok": True, "mode": mode}))
    sys.exit(0)

mark("is_encrypted")
enc = dll.leaflet_pdf_is_encrypted(pbytes)
if password:
    mark("authenticate")
    dll.leaflet_pdf_authenticate(pbytes, password.encode("utf-8"))

mark("has_permission")
dll.leaflet_pdf_has_permission(pbytes, 0)
dll.leaflet_pdf_has_permission(pbytes, 1)

mark("inspect")
page_count = ctypes.c_int(0)
is_cmyk = ctypes.c_int(0)
needs_pw = ctypes.c_int(0)
sizes = (ctypes.c_double * (64 * 2))()
ok_inspect = dll.leaflet_pdf_inspect(
    pbytes, ctypes.byref(page_count), sizes, 64, ctypes.byref(is_cmyk), ctypes.byref(needs_pw)
)

n_pages = max(0, page_count.value) if ok_inspect else 0
search_pages = min(n_pages, 16) if mode == "full" else min(n_pages, 8)
probe_pages = [0] if n_pages > 0 else [0]
if n_pages > 1 and mode == "full":
    probe_pages = list(range(min(n_pages, 4)))

queries = (b"needle", b"a", b"1", "검색".encode("utf-8")) if mode == "full" else (b"a", b"1", "의".encode("utf-8"))

mark("search_open")
h = dll.leaflet_pdf_search_open(pbytes)
if h:
    try:
        for q in queries:
            mark(f"search_chunk:{q.decode('utf-8', 'replace')}")
            raw = ctypes.c_char_p()
            ok = dll.leaflet_pdf_search_chunk(h, q, 0, max(1, search_pages), 512, ctypes.byref(raw))
            if raw.value:
                if ok:
                    data = json.loads(raw.value.decode("utf-8"))
                    assert isinstance(data, list)
                dll.leaflet_pdf_free(raw)
    finally:
        mark("search_close")
        dll.leaflet_pdf_search_close(h)

buf = (ctypes.c_float * (256 * 4))()
cnt = ctypes.c_int(0)
for p in probe_pages:
    for q in queries[:3]:
        mark(f"search_page:p{p}:{q.decode('utf-8', 'replace')}")
        dll.leaflet_pdf_search_page(pbytes, p, q, buf, 256, ctypes.byref(cnt))

    mark(f"select_text:p{p}")
    txt = ctypes.c_void_p()
    dll.leaflet_pdf_select_text(pbytes, p, 0.0, 0.0, 600.0, 800.0, buf, 256, ctypes.byref(cnt), ctypes.byref(txt))
    free_if(txt)

    mark(f"word_at:p{p}")
    wrect = (ctypes.c_float * 4)()
    wtxt = ctypes.c_void_p()
    dll.leaflet_pdf_word_at(pbytes, p, 80.0, 80.0, wrect, ctypes.byref(wtxt))
    free_if(wtxt)

    mark(f"reading_order_text:p{p}")
    rtxt = ctypes.c_void_p()
    dll.leaflet_pdf_reading_order_text(pbytes, p, 0.0, 0.0, 0.0, 0.0, ctypes.byref(rtxt))
    free_if(rtxt)

    mark(f"page_links:p{p}")
    lptr = ctypes.c_void_p()
    dll.leaflet_pdf_page_links(pbytes, p, ctypes.byref(lptr))
    free_if(lptr)

    mark(f"page_annots:p{p}")
    aptr = ctypes.c_void_p()
    dll.leaflet_pdf_page_annots(pbytes, p, ctypes.byref(aptr))
    free_if(aptr)

mark("outline")
optr = ctypes.c_void_p()
dll.leaflet_pdf_outline(pbytes, ctypes.byref(optr))
free_if(optr)

mark("render_bgra")
rw = ctypes.c_int(0)
rh = ctypes.c_int(0)
rs = ctypes.c_int(0)
pix = ctypes.c_void_p()
dll.leaflet_pdf_render_bgra(pbytes, 0, ctypes.c_float(0.5), 256, ctypes.byref(rw), ctypes.byref(rh), ctypes.byref(rs), ctypes.byref(pix))
free_if(pix)

if mode == "full":
    mark("render_overprint_bgra")
    dll.leaflet_pdf_render_overprint_bgra(pbytes, 0, ctypes.c_float(0.5), 256, ctypes.byref(rw), ctypes.byref(rh), ctypes.byref(rs), ctypes.byref(pix))
    free_if(pix)

    mark("render_clip_bgra")
    act = (ctypes.c_float * 4)()
    dll.leaflet_pdf_render_clip_bgra(
        pbytes, 0, ctypes.c_float(0.5),
        ctypes.c_float(0.0), ctypes.c_float(0.0), ctypes.c_float(200.0), ctypes.c_float(200.0),
        256, act, ctypes.byref(rw), ctypes.byref(rh), ctypes.byref(rs), ctypes.byref(pix),
    )
    free_if(pix)

print(json.dumps({"ok": True, "pages": n_pages, "encrypted": enc, "needs_pw": needs_pw.value}))
"""


def _resolve_bridge_dll() -> Path:
    override = os.environ.get("LEAFLET_BRIDGE_DLL", "").strip()
    if override:
        return Path(override)
    return DEFAULT_BRIDGE_DLL


def _parse_last_json_line(stdout: str) -> dict:
    for line in reversed(stdout.splitlines()):
        s = line.strip()
        if s.startswith("{") and s.endswith("}"):
            return json.loads(s)
    return {}


@unittest.skipUnless(os.name == "nt", "Windows native crash-guard tests")
class NativeCrashGuardTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.bridge_dll = _resolve_bridge_dll()

    def _run_dll_probe(self, pdf_path: Path, mode: str = "full", password: str = "", timeout: int = 45):
        if not self.bridge_dll.is_file():
            self.skipTest(f"Bridge DLL not found: {self.bridge_dll}")
        env = os.environ.copy()
        env["PYTHONUTF8"] = "1"
        env["PYTHONIOENCODING"] = "utf-8"
        env.setdefault("ASAN_OPTIONS", "detect_leaks=0:halt_on_error=1:abort_on_error=1")
        mupdf_dir = str(Path(pymupdf.__file__).parent)
        proc = subprocess.run(
            [sys.executable, "-c", _DLL_PROBE_SCRIPT, str(self.bridge_dll), mupdf_dir, str(pdf_path), mode, password],
            cwd=ROOT,
            env=env,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=timeout,
        )
        if proc.returncode != 0:
            last_step = next(
                (line for line in reversed(proc.stderr.splitlines()) if line.startswith("STEP:")),
                "STEP:unknown",
            )
            self.fail(
                f"Native crash/failure on {pdf_path.name} (mode={mode}, pw={'yes' if password else 'no'}) "
                f"rc=0x{proc.returncode & 0xFFFFFFFF:08X} ({proc.returncode}) last={last_step}\n"
                f"STDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr[-2000:]}"
            )
        return _parse_last_json_line(proc.stdout)

    def _build_synthetic_pdfs(self) -> list[tuple[str, Path, str]]:
        pdfs: list[tuple[str, Path, str]] = []

        # 1. Single page with 60 repeated multi-language hits.
        multi_hit = self.root / "multi_hit.pdf"
        with pymupdf.open() as doc:
            page = doc.new_page(width=480, height=1200)
            for i in range(60):
                page.insert_text((32, 24 + i * 18), f"alpha needle beta 1 line {i} 검색 테스트")
            doc.save(multi_hit)
        pdfs.append(("multi_hit", multi_hit, ""))

        # 2. Rotations 0/90/180/270 + non-origin CropBox + annotations + link + TOC.
        rotated = self.root / "rotated_annot_link_outline.pdf"
        with pymupdf.open() as doc:
            for idx, rot in enumerate((0, 90, 180, 270)):
                p = doc.new_page(width=420, height=560)
                p.insert_text((60, 80), f"Page {idx + 1} needle link target")
                p.insert_text((60, 110), "Second needle highlight line")
                p.set_cropbox(pymupdf.Rect(20, 20, 400, 540))
                p.set_rotation(rot)
                p.add_text_annot((80, 140), f"Note on page {idx + 1}")
                hits = p.search_for("highlight")
                if hits:
                    p.add_highlight_annot(hits[0])
                p.insert_link({"kind": pymupdf.LINK_URI, "from": pymupdf.Rect(60, 65, 220, 90), "uri": "https://example.com"})
            doc.set_toc([[1, "Section 1", 1], [2, "Subsection 1.1", 2], [1, "Section 2", 3]])
            doc.save(rotated)
        pdfs.append(("rotated_annot_link_outline", rotated, ""))

        # 3. Blank page.
        blank = self.root / "blank.pdf"
        with pymupdf.open() as doc:
            doc.new_page(width=400, height=400)
            doc.save(blank)
        pdfs.append(("blank", blank, ""))

        # 4. AES-256 open-password PDF (probed both unauthenticated and authenticated).
        enc = self.root / "encrypted_open.pdf"
        with pymupdf.open() as doc:
            p = doc.new_page(width=400, height=400)
            for i in range(10):
                p.insert_text((40, 40 + i * 18), f"Secret needle {i}")
            doc.save(enc, encryption=pymupdf.PDF_ENCRYPT_AES_256, user_pw="secret", owner_pw="owner")
        pdfs.append(("encrypted_locked", enc, ""))
        pdfs.append(("encrypted_authed", enc, "secret"))

        # 5. Corrupt/truncated bytes.
        corrupt = self.root / "corrupt.pdf"
        corrupt.write_bytes(b"%PDF-1.7\n1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\ntruncated")
        pdfs.append(("corrupt", corrupt, ""))

        return pdfs

    def test_mupdf_bridge_all_exports_on_stress_synthetic_pdfs(self):
        self._run_dll_probe(self.root / "unused.pdf", mode="lut")
        for label, path, pw in self._build_synthetic_pdfs():
            with self.subTest(case=label):
                self._run_dll_probe(path, mode="full", password=pw)

    def test_mupdf_bridge_real_corpus_no_crash(self):
        corpus_dir = ROOT / "test"
        pdf_files = sorted(corpus_dir.rglob("*.pdf")) if corpus_dir.is_dir() else []
        if not pdf_files:
            # CI checkouts may not ship local corpus PDFs; still verify the probe path cleanly.
            sample = self.root / "ci_fallback.pdf"
            with pymupdf.open() as doc:
                p = doc.new_page(width=400, height=800)
                for i in range(25):
                    p.insert_text((36, 30 + i * 20), f"Corpus fallback needle {i}")
                doc.save(sample)
            pdf_files = [sample]

        for pdf in pdf_files:
            with self.subTest(pdf=pdf.name):
                self._run_dll_probe(pdf, mode="corpus", timeout=60)

    def test_qt_shell_real_exe_multi_hit_and_rapid_shutdown(self):
        if not QT_SHELL_EXE.is_file():
            self.skipTest("leaflet-qt.exe is not built")

        settings_path = self.root / "settings.json"
        multi_pdf = self.root / "shell_multi_hit.pdf"
        with pymupdf.open() as doc:
            p0 = doc.new_page(width=400, height=560)
            p0.insert_text((40, 80), "Hello Parity Page 1")
            p1 = doc.new_page(width=400, height=1100)
            for i in range(60):
                p1.insert_text((36, 24 + i * 16), f"Unique Target Page 2 line {i}")
            doc.save(multi_pdf)

        def run_shell(args: list[str]) -> subprocess.CompletedProcess:
            env = os.environ.copy()
            env.pop("QT_QPA_PLATFORM", None)
            env["LEAFLET_SMOKE_SETTINGS"] = str(settings_path)
            env["SPDF_UI_LANGUAGE"] = "ko"
            env["PYTHONUTF8"] = "1"
            return subprocess.run(
                [str(QT_SHELL_EXE), *args],
                cwd=ROOT,
                env=env,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=60,
            )

        res_parity = run_shell(["--smoke-parity", str(multi_pdf)])
        self.assertEqual(res_parity.returncode, 0, f"STDOUT:\n{res_parity.stdout}\nSTDERR:\n{res_parity.stderr}")
        payload = _parse_last_json_line(res_parity.stdout)
        self.assertTrue(payload.get("ok"), payload)
        # Verify 60 hits on a tall page (h=1100) without ThumbnailList stack overflow.
        self.assertGreaterEqual(payload.get("searchHitCount", 0), 50)
        self.assertGreaterEqual(payload.get("renderedFilteredThumbs", 0), 1)

        # Rapid shutdown smoke on a 12-page PDF while background raster workers are active.
        long_pdf = self.root / "shell_12pages.pdf"
        with pymupdf.open() as doc:
            for i in range(12):
                p = doc.new_page(width=420, height=595)
                p.insert_text((40, 80), f"Shutdown smoke page {i + 1}")
                p.draw_rect((40, 120, 360, 480), color=(0.1, 0.3, 0.6), fill=(0.9, 0.94, 0.98))
            doc.save(long_pdf)

        res_shutdown = run_shell(["--smoke", str(long_pdf)])
        self.assertEqual(res_shutdown.returncode, 0, f"STDOUT:\n{res_shutdown.stdout}\nSTDERR:\n{res_shutdown.stderr}")

    def test_editor_worker_real_exe_operations_and_bad_inputs(self):
        if not EDITOR_EXE.is_file():
            self.skipTest("leaflet-editor.exe is not built")

        src = self.root / "editor_src.pdf"
        out = self.root / "editor_out.pdf"
        out_pdfa = self.root / "editor_pdfa.pdf"
        with pymupdf.open() as doc:
            for i in range(2):
                doc.new_page(width=400, height=560).insert_text((48, 80), f"Editor page {i + 1}")
            doc.save(src)

        def call_editor(req: dict):
            return subprocess.run(
                [str(EDITOR_EXE)],
                input=json.dumps(req, ensure_ascii=False).encode("utf-8"),
                capture_output=True,
                timeout=60,
            )

        ops = [
            {"action": "note", "page": 0, "x": 100, "y": 140, "text": "Crash guard memo"},
            {
                "action": "stamp_image",
                "page": 0,
                "rect": [120, 200, 180, 260],
                "image_base64": _PNG_2X2_B64,
                "opacity": 0.9,
            },
            {"action": "text", "page": 0, "x": 60, "y": 320, "text": "Added line"},
            {"action": "rotate_pages", "pages": [1], "degrees": 90},
            {"action": "duplicate_pages", "pages": [0]},
        ]
        res = call_editor({"source": str(src), "output": str(out), "operations": ops})
        self.assertEqual(res.returncode, 0, res.stderr.decode("utf-8", "replace"))
        reply = json.loads(res.stdout.decode("utf-8"))
        self.assertNotIn("error", reply, reply)
        with pymupdf.open(out) as doc:
            self.assertEqual(len(doc), 3)

        res_pdfa = call_editor({"source": str(out), "output": str(out_pdfa), "operations": [], "save_pdfa": True})
        self.assertEqual(res_pdfa.returncode, 0, res_pdfa.stderr.decode("utf-8", "replace"))
        with pymupdf.open(out_pdfa) as doc:
            self.assertEqual(len(doc), 3)

        # Bad inputs: missing file and corrupt PDF must fail cleanly with JSON error, never crash.
        corrupt = self.root / "editor_corrupt.pdf"
        corrupt.write_bytes(b"%PDF-1.7 broken")
        for bad_path in (self.root / "missing.pdf", corrupt):
            res_bad = call_editor({"source": str(bad_path), "output": str(self.root / "bad_out.pdf"), "operations": []})
            self.assertNotEqual(res_bad.returncode, 0)
            self.assertNotIn(res_bad.returncode & 0xFFFFFFFF, (0xC0000005, 0xC0000409, 0xC0000374))
            bad_reply = json.loads(res_bad.stdout.decode("utf-8"))
            self.assertIn("error", bad_reply)


if __name__ == "__main__":
    unittest.main()
