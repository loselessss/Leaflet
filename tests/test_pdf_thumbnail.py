import ctypes
from ctypes import wintypes
import io
from pathlib import Path
import struct
import sys
import tempfile
import unittest
import zipfile

from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
THUMB_DLL = ROOT / "native" / "bin" / "leaflet_pdf_thumbnail.dll"


class _GUID(ctypes.Structure):
    _fields_ = [
        ("Data1", wintypes.DWORD),
        ("Data2", wintypes.WORD),
        ("Data3", wintypes.WORD),
        ("Data4", ctypes.c_ubyte * 8),
    ]


class _BITMAP(ctypes.Structure):
    _fields_ = [
        ("bmType", wintypes.LONG),
        ("bmWidth", wintypes.LONG),
        ("bmHeight", wintypes.LONG),
        ("bmWidthBytes", wintypes.LONG),
        ("bmPlanes", wintypes.WORD),
        ("bmBitsPixel", wintypes.WORD),
        ("bmBits", ctypes.c_void_p),
    ]


class _BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [
        ("biSize", wintypes.DWORD),
        ("biWidth", wintypes.LONG),
        ("biHeight", wintypes.LONG),
        ("biPlanes", wintypes.WORD),
        ("biBitCount", wintypes.WORD),
        ("biCompression", wintypes.DWORD),
        ("biSizeImage", wintypes.DWORD),
        ("biXPelsPerMeter", wintypes.LONG),
        ("biYPelsPerMeter", wintypes.LONG),
        ("biClrUsed", wintypes.DWORD),
        ("biClrImportant", wintypes.DWORD),
    ]


class _BITMAPINFO(ctypes.Structure):
    _fields_ = [
        ("bmiHeader", _BITMAPINFOHEADER),
        ("bmiColors", wintypes.DWORD * 3),
    ]


def _guid(s: str) -> _GUID:
    import uuid
    u = uuid.UUID(s)
    b = u.bytes_le
    data4 = (ctypes.c_ubyte * 8).from_buffer_copy(b[8:16])
    return _GUID(u.time_low, u.time_mid, u.time_hi_version, data4)


def _vtable(ptr: ctypes.c_void_p):
    return ctypes.cast(ptr, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents


def _com_release(ptr: ctypes.c_void_p) -> None:
    if ptr and ptr.value:
        release = ctypes.WINFUNCTYPE(wintypes.ULONG, ctypes.c_void_p)(_vtable(ptr)[2])
        release(ptr)


def _com_qi(ptr: ctypes.c_void_p, iid: _GUID) -> ctypes.c_void_p:
    qi = ctypes.WINFUNCTYPE(ctypes.c_long, ctypes.c_void_p, ctypes.POINTER(_GUID), ctypes.POINTER(ctypes.c_void_p))(
        _vtable(ptr)[0]
    )
    out = ctypes.c_void_p()
    hr = qi(ptr, ctypes.byref(iid), ctypes.byref(out))
    if hr != 0:
        raise OSError(f"QueryInterface failed: 0x{hr & 0xFFFFFFFF:08X}")
    return out


def _stream_from_bytes(data: bytes) -> ctypes.c_void_p:
    kernel32 = ctypes.windll.kernel32
    ole32 = ctypes.oledll.ole32
    kernel32.GlobalAlloc.restype = ctypes.c_void_p
    kernel32.GlobalAlloc.argtypes = [wintypes.UINT, ctypes.c_size_t]
    kernel32.GlobalLock.restype = ctypes.c_void_p
    kernel32.GlobalLock.argtypes = [ctypes.c_void_p]
    kernel32.GlobalUnlock.argtypes = [ctypes.c_void_p]
    kernel32.GlobalFree.argtypes = [ctypes.c_void_p]

    GMEM_MOVEABLE = 0x0002
    hmem = kernel32.GlobalAlloc(GMEM_MOVEABLE, max(1, len(data)))
    if not hmem:
        raise MemoryError("GlobalAlloc failed")
    locked = kernel32.GlobalLock(hmem)
    if not locked:
        kernel32.GlobalFree(hmem)
        raise MemoryError("GlobalLock failed")
    if data:
        ctypes.memmove(locked, data, len(data))
    kernel32.GlobalUnlock(hmem)
    stream = ctypes.c_void_p()
    hr = ole32.CreateStreamOnHGlobal(ctypes.c_void_p(hmem), True, ctypes.byref(stream))
    if hr != 0:
        kernel32.GlobalFree(hmem)
        raise OSError(f"CreateStreamOnHGlobal failed: 0x{hr & 0xFFFFFFFF:08X}")
    return stream


def _render_thumbnail(dll: ctypes.WinDLL, data: bytes, side: int = 256) -> tuple[int, int, int, tuple[int, int, int] | None]:
    CLSID_THUMB = _guid("7b441eff-f232-4f21-9b1a-78639d8c6646")
    IID_CLASSFACTORY = _guid("00000001-0000-0000-C000-000000000046")
    IID_INIT_STREAM = _guid("b824b49d-22ac-4161-ac8a-9916e8fa3f7f")
    IID_THUMB = _guid("e357fccd-a995-4576-b01f-234630154e96")

    get_obj = dll.DllGetClassObject
    get_obj.argtypes = [ctypes.POINTER(_GUID), ctypes.POINTER(_GUID), ctypes.POINTER(ctypes.c_void_p)]
    get_obj.restype = ctypes.c_long

    factory = ctypes.c_void_p()
    hr = get_obj(ctypes.byref(CLSID_THUMB), ctypes.byref(IID_CLASSFACTORY), ctypes.byref(factory))
    if hr != 0:
        raise OSError(f"DllGetClassObject failed: 0x{hr & 0xFFFFFFFF:08X}")

    init_stream = ctypes.c_void_p()
    thumb = ctypes.c_void_p()
    stream = ctypes.c_void_p()
    hbitmap = wintypes.HBITMAP()
    try:
        create_inst = ctypes.WINFUNCTYPE(
            ctypes.c_long, ctypes.c_void_p, ctypes.c_void_p, ctypes.POINTER(_GUID), ctypes.POINTER(ctypes.c_void_p)
        )(_vtable(factory)[3])
        hr = create_inst(factory, None, ctypes.byref(IID_INIT_STREAM), ctypes.byref(init_stream))
        if hr != 0:
            return hr, 0, 0, None

        stream = _stream_from_bytes(data)
        init_fn = ctypes.WINFUNCTYPE(ctypes.c_long, ctypes.c_void_p, ctypes.c_void_p, wintypes.DWORD)(
            _vtable(init_stream)[3]
        )
        hr = init_fn(init_stream, stream, 0)
        if hr != 0:
            return hr, 0, 0, None

        thumb = _com_qi(init_stream, IID_THUMB)
        get_thumb = ctypes.WINFUNCTYPE(
            ctypes.c_long,
            ctypes.c_void_p,
            wintypes.UINT,
            ctypes.POINTER(wintypes.HBITMAP),
            ctypes.POINTER(ctypes.c_int),
        )(_vtable(thumb)[3])
        alpha = ctypes.c_int(0)
        hr = get_thumb(thumb, side, ctypes.byref(hbitmap), ctypes.byref(alpha))
        if hr != 0 or not hbitmap:
            return hr, 0, 0, None

        gdi32 = ctypes.windll.gdi32
        user32 = ctypes.windll.user32
        gdi32.GetObjectW.argtypes = [wintypes.HGDIOBJ, ctypes.c_int, ctypes.c_void_p]
        gdi32.GetObjectW.restype = ctypes.c_int
        gdi32.GetDIBits.argtypes = [
            wintypes.HDC, wintypes.HBITMAP, wintypes.UINT, wintypes.UINT,
            ctypes.c_void_p, ctypes.c_void_p, wintypes.UINT,
        ]
        gdi32.GetDIBits.restype = ctypes.c_int
        gdi32.DeleteObject.argtypes = [wintypes.HGDIOBJ]
        gdi32.DeleteObject.restype = wintypes.BOOL
        user32.GetDC.argtypes = [wintypes.HWND]
        user32.GetDC.restype = wintypes.HDC
        user32.ReleaseDC.argtypes = [wintypes.HWND, wintypes.HDC]
        user32.ReleaseDC.restype = ctypes.c_int

        bm = _BITMAP()
        gdi32.GetObjectW(hbitmap.value, ctypes.sizeof(bm), ctypes.byref(bm))
        w, h = bm.bmWidth, bm.bmHeight
        bmi = _BITMAPINFO()
        bmi.bmiHeader.biSize = ctypes.sizeof(_BITMAPINFOHEADER)
        bmi.bmiHeader.biWidth = w
        bmi.bmiHeader.biHeight = -h
        bmi.bmiHeader.biPlanes = 1
        bmi.bmiHeader.biBitCount = 32
        buf = (ctypes.c_ubyte * (w * h * 4))()
        hdc = user32.GetDC(None)
        try:
            gdi32.GetDIBits(hdc, hbitmap.value, 0, h, buf, ctypes.byref(bmi), 0)
        finally:
            user32.ReleaseDC(None, hdc)
        cx, cy = w // 2, h // 2
        idx = (cy * w + cx) * 4
        rgb = (int(buf[idx + 2]), int(buf[idx + 1]), int(buf[idx]))
        return hr, w, h, rgb
    finally:
        if hbitmap and hbitmap.value:
            gdi32 = ctypes.windll.gdi32
            gdi32.DeleteObject.argtypes = [wintypes.HGDIOBJ]
            gdi32.DeleteObject(hbitmap.value)
        _com_release(stream)
        _com_release(thumb)
        _com_release(init_stream)
        _com_release(factory)


def _png_bytes(rgb: tuple[int, int, int], size: tuple[int, int] = (320, 420), alpha: int = 255) -> bytes:
    buf = io.BytesIO()
    if alpha < 255:
        img = Image.new("RGBA", size, (*rgb, alpha))
    else:
        img = Image.new("RGB", size, rgb)
    img.save(buf, format="PNG")
    return buf.getvalue()


def _multicolor_png_bytes(size: tuple[int, int] = (320, 420)) -> bytes:
    # Produces rich pixel data that triggers dynamic Huffman DEFLATE blocks in ZIP.
    img = Image.new("RGB", size)
    px = img.load()
    w, h = size
    for y in range(h):
        for x in range(w):
            px[x, y] = (30 + (x * 7 + y * 3) % 10, 120 + (y * 5) % 15, 215 + (x * 11) % 10)
    # Paint a uniform solid center swatch for exact color assertion.
    for y in range(h // 3, (2 * h) // 3):
        for x in range(w // 3, (2 * w) // 3):
            px[x, y] = (35, 95, 220)
    buf = io.BytesIO()
    img.save(buf, format="PNG")
    return buf.getvalue()


def _tiff_bytes(rgb: tuple[int, int, int], size: tuple[int, int] = (200, 160)) -> bytes:
    buf = io.BytesIO()
    Image.new("RGB", size, rgb).save(buf, format="TIFF")
    return buf.getvalue()


def _make_dos_eps(tiff: bytes) -> bytes:
    ps = b"%!PS-Adobe-3.0 EPSF-3.0\n%%BoundingBox: 0 0 100 100\nshowpage\n"
    ps_off = 30
    tiff_off = ps_off + len(ps)
    header = struct.pack("<4sIIIIIIH", b"\xC5\xD0\xD3\xC6", ps_off, len(ps), 0, 0, tiff_off, len(tiff), 0xFFFF)
    return header + ps + tiff


def _make_pdf_bytes(rgb01: tuple[float, float, float]) -> bytes:
    import pymupdf
    doc = pymupdf.open()
    page = doc.new_page(width=200, height=280)
    page.draw_rect(page.rect, color=rgb01, fill=rgb01)
    data = doc.tobytes()
    doc.close()
    return data


def _make_ole_hwp_bytes(prv_image: bytes | None) -> bytes:
    ole32 = ctypes.oledll.ole32
    with tempfile.TemporaryDirectory() as td:
        path = Path(td) / "test.hwp"
        stg = ctypes.c_void_p()
        hr = ole32.StgCreateDocfile(str(path), 0x00001000 | 0x00000002 | 0x00000010, 0, ctypes.byref(stg))
        if hr != 0:
            raise OSError(f"StgCreateDocfile failed: {hr}")
        stg_vt = _vtable(stg)
        create_stm = ctypes.WINFUNCTYPE(
            ctypes.c_long,
            ctypes.c_void_p,
            wintypes.LPCWSTR,
            wintypes.DWORD,
            wintypes.DWORD,
            wintypes.DWORD,
            ctypes.POINTER(ctypes.c_void_p),
        )(stg_vt[3])
        commit_stg = ctypes.WINFUNCTYPE(ctypes.c_long, ctypes.c_void_p, wintypes.DWORD)(stg_vt[9])
        try:
            if prv_image is not None:
                stm = ctypes.c_void_p()
                if create_stm(stg, "PrvImage", 0x00001000 | 0x00000002 | 0x00000010, 0, 0, ctypes.byref(stm)) != 0:
                    raise OSError("CreateStream PrvImage failed")
                try:
                    write_stm = ctypes.WINFUNCTYPE(
                        ctypes.c_long, ctypes.c_void_p, ctypes.c_void_p, wintypes.ULONG, ctypes.POINTER(wintypes.ULONG)
                    )(_vtable(stm)[4])
                    written = wintypes.ULONG(0)
                    if write_stm(stm, prv_image, len(prv_image), ctypes.byref(written)) != 0:
                        raise OSError("Write PrvImage failed")
                finally:
                    _com_release(stm)
            commit_stg(stg, 0)
        finally:
            _com_release(stg)
        return path.read_bytes()


def _zip_bytes(entries: dict[str, bytes], compress: int = zipfile.ZIP_DEFLATED) -> bytes:
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w", compression=compress) as z:
        for name, content in entries.items():
            z.writestr(name, content)
    return buf.getvalue()


@unittest.skipUnless(sys.platform == "win32" and THUMB_DLL.is_file(), "Windows thumbnail DLL required")
class ExplorerThumbnailTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        ctypes.oledll.ole32.CoInitializeEx(None, 0)
        cls.dll = ctypes.WinDLL(str(THUMB_DLL))

    @classmethod
    def tearDownClass(cls) -> None:
        ctypes.windll.ole32.CoUninitialize()

    def _assert_close(self, rgb: tuple[int, int, int] | None, target: tuple[int, int, int], tol: int = 12) -> None:
        self.assertIsNotNone(rgb)
        assert rgb is not None
        for a, b in zip(rgb, target):
            self.assertLessEqual(abs(a - b), tol, f"Expected {target}, got {rgb}")

    def test_pdf_and_ai_thumbnails(self) -> None:
        pdf_bytes = _make_pdf_bytes((0.86, 0.16, 0.16))
        hr, w, h, rgb = _render_thumbnail(self.dll, pdf_bytes, 200)
        self.assertEqual(hr, 0)
        self.assertLessEqual(max(w, h), 200)
        self._assert_close(rgb, (220, 41, 41), tol=18)

        # PDF-compatible AI uses the same PDF path.
        hr2, w2, h2, rgb2 = _render_thumbnail(self.dll, pdf_bytes, 160)
        self.assertEqual(hr2, 0)
        self.assertLessEqual(max(w2, h2), 160)
        self._assert_close(rgb2, (220, 41, 41), tol=18)

    def test_eps_dos_binary_tiff_and_ascii_fallback(self) -> None:
        eps_with_tiff = _make_dos_eps(_tiff_bytes((20, 150, 220)))
        hr, w, h, rgb = _render_thumbnail(self.dll, eps_with_tiff, 180)
        self.assertEqual(hr, 0)
        self.assertLessEqual(max(w, h), 180)
        self._assert_close(rgb, (20, 150, 220))

        plain_eps = b"%!PS-Adobe-3.0 EPSF-3.0\n%%BoundingBox: 0 0 100 100\nshowpage\n"
        hr_fail, _, _, _ = _render_thumbnail(self.dll, plain_eps, 180)
        self.assertLess(hr_fail, 0)

    def test_hwp_ole_preview_and_alpha_over_white(self) -> None:
        # 50% alpha pure red over white should composite to roughly (255, 128, 128).
        hwp_bytes = _make_ole_hwp_bytes(_png_bytes((255, 0, 0), alpha=128))
        hr, w, h, rgb = _render_thumbnail(self.dll, hwp_bytes, 256)
        self.assertEqual(hr, 0)
        self.assertLessEqual(max(w, h), 256)
        self._assert_close(rgb, (255, 128, 128), tol=10)

        empty_hwp = _make_ole_hwp_bytes(None)
        hr_fail, _, _, _ = _render_thumbnail(self.dll, empty_hwp, 256)
        self.assertLess(hr_fail, 0)

    def test_hwpx_deflated_dynamic_huffman_preview(self) -> None:
        hwpx_bytes = _zip_bytes({
            "mimetype": b"application/hwp+zip",
            "Preview/PrvImage.png": _multicolor_png_bytes(),
        })
        hr, w, h, rgb = _render_thumbnail(self.dll, hwpx_bytes, 240)
        self.assertEqual(hr, 0)
        self.assertLessEqual(max(w, h), 240)
        self._assert_close(rgb, (35, 95, 220), tol=12)

    def test_epub3_epub2_and_nocover_fallback(self) -> None:
        container = (
            '<?xml version="1.0" encoding="UTF-8"?>'
            '<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">'
            '<rootfiles><rootfile full-path="OEBPS/content.opf" '
            'media-type="application/oebps-package+xml"/></rootfiles></container>'
        ).encode("utf-8")

        epub3 = _zip_bytes({
            "mimetype": b"application/epub+zip",
            "META-INF/container.xml": container,
            "OEBPS/content.opf": (
                '<package version="3.0" xmlns="http://www.idpf.org/2007/opf">'
                '<manifest>'
                '<item id="cov" href="images/cover.png" media-type="image/png" properties="cover-image"/>'
                '</manifest></package>'
            ).encode("utf-8"),
            "OEBPS/images/cover.png": _png_bytes((220, 40, 40)),
        })
        hr3, w3, h3, rgb3 = _render_thumbnail(self.dll, epub3, 256)
        self.assertEqual(hr3, 0)
        self.assertLessEqual(max(w3, h3), 256)
        self._assert_close(rgb3, (220, 40, 40))

        epub2 = _zip_bytes({
            "mimetype": b"application/epub+zip",
            "META-INF/container.xml": container,
            "OEBPS/content.opf": (
                '<package version="2.0" xmlns="http://www.idpf.org/2007/opf">'
                '<metadata><meta content="cover-page" name="cover"/></metadata>'
                '<manifest>'
                '<item id="cover-page" href="text/cover.xhtml" media-type="application/xhtml+xml"/>'
                '<item id="front" href="images/front.png" media-type="image/png"/>'
                '</manifest></package>'
            ).encode("utf-8"),
            "OEBPS/text/cover.xhtml": (
                '<html><body><img src="../images/front.png" alt="cover"/></body></html>'
            ).encode("utf-8"),
            "OEBPS/images/front.png": _png_bytes((30, 170, 70)),
        })
        hr2, w2, h2, rgb2 = _render_thumbnail(self.dll, epub2, 256)
        self.assertEqual(hr2, 0)
        self.assertLessEqual(max(w2, h2), 256)
        self._assert_close(rgb2, (30, 170, 70))

        epub_no_cover = _zip_bytes({
            "mimetype": b"application/epub+zip",
            "META-INF/container.xml": container,
            "OEBPS/content.opf": (
                '<package version="3.0" xmlns="http://www.idpf.org/2007/opf">'
                '<manifest><item id="ch1" href="ch1.xhtml" media-type="application/xhtml+xml"/></manifest>'
                '</package>'
            ).encode("utf-8"),
            "OEBPS/ch1.xhtml": b"<html><body><p>Text only</p></body></html>",
        })
        hr_none, _, _, _ = _render_thumbnail(self.dll, epub_no_cover, 256)
        self.assertLess(hr_none, 0)

    def test_installer_registers_all_six_thumbnail_handlers(self) -> None:
        iss = (ROOT / "packaging" / "installer.iss").read_text(encoding="utf-8")
        for prog_id in ("{#MyProgId}", "{#MyAiProgId}", "{#MyEpsProgId}",
                        "{#MyHwpProgId}", "{#MyHwpxProgId}", "{#MyEpubProgId}"):
            needle = (
                f'Subkey: "Software\\Classes\\{prog_id}\\shellex\\'
                '{{e357fccd-a995-4576-b01f-234630154e96}"; '
                'ValueType: string; ValueData: "{#MyPdfThumbnailClsid}"'
            )
            self.assertIn(needle, iss, f"Missing ThumbnailHandler registration for {prog_id}")


if __name__ == "__main__":
    unittest.main()
