"""탐색기 '연결 프로그램'에 Leaflet 등록/해제 (설계 §8).

현재 사용자(HKCU)에만 쓰므로 관리자 권한이 필요 없고, 기본 PDF 뷰어를
빼앗지도 않는다 — 우클릭 '연결 프로그램' 후보로만 나타난다. 기본 앱
지정은 Windows 설정에서 사용자가 직접.

    python -m tools.windows.register_filetype            # 등록
    python -m tools.windows.register_filetype --unregister
"""
import ctypes
import os
from pathlib import Path
import sys
import winreg

PROG_ID = "sPDF.Document"
LEGACY_PROG_ID = "PDFEditor.Document"
from pdfeditor.meta import APP_NAME
FILE_TYPES = ((".pdf", PROG_ID, "PDF", "spdf_doc.ico"),
              (".ai", "Leaflet.Illustrator", "AI", "leaflet_ai.ico"),
              (".eps", "Leaflet.EPS", "EPS", "leaflet_eps.ico"),
              (".hwp", "Leaflet.HWP", "HWP", "leaflet_hwp.ico"),
              (".hwpx", "Leaflet.HWPX", "HWPX", "leaflet_hwpx.ico"),
              (".epub", "Leaflet.EPUB", "EPUB", "leaflet_epub.ico"))
THUMBNAIL_CLSID = "{7b441eff-f232-4f21-9b1a-78639d8c6646}"
THUMBNAIL_HANDLER_GUID = "{e357fccd-a995-4576-b01f-234630154e96}"
OVERLAY_ICONS = {
    ".pdf": "pdf_overlay.ico",
    ".ai": "ai_overlay.ico",
    ".eps": "eps_overlay.ico",
    ".hwp": "hwp_overlay.ico",
    ".hwpx": "hwpx_overlay.ico",
    ".epub": "epub_overlay.ico",
}
EXTENSIONS = tuple(item[0] for item in FILE_TYPES)
HERE = str(Path(__file__).resolve().parents[2])


def _notify_shell():
    try:
        ctypes.windll.shell32.SHChangeNotify(0x08000000, 0, None, None)
    except Exception:
        pass


def _pythonw():
    """run.py를 콘솔 없이 띄울 pythonw.exe 경로."""
    cand = os.path.join(os.path.dirname(sys.executable), "pythonw.exe")
    return cand if os.path.exists(cand) else sys.executable


def register():
    pythonw = _pythonw()
    runpy = os.path.join(HERE, "run.py")
    command = '"%s" "%s" "%%1"' % (pythonw, runpy)
    thumbnail_dll = os.path.join(HERE, "native", "bin", "leaflet_pdf_thumbnail.dll")
    has_thumb = os.path.isfile(thumbnail_dll)

    if has_thumb:
        clsid_base = r"Software\Classes\CLSID\%s" % THUMBNAIL_CLSID
        with winreg.CreateKey(winreg.HKEY_CURRENT_USER, clsid_base) as k:
            winreg.SetValueEx(k, "", 0, winreg.REG_SZ, "Leaflet document thumbnails")
        with winreg.CreateKey(winreg.HKEY_CURRENT_USER, clsid_base + r"\InprocServer32") as k:
            winreg.SetValueEx(k, "", 0, winreg.REG_SZ, thumbnail_dll)
            winreg.SetValueEx(k, "ThreadingModel", 0, winreg.REG_SZ, "Free")

    for extension, prog_id, label, icon in FILE_TYPES:
        base = r"Software\Classes\%s" % prog_id
        for suffix, value in (("", label),
                              (r"\DefaultIcon", '"%s",0' % os.path.join(HERE, "assets", icon)),
                              (r"\shell\open\command", command)):
            with winreg.CreateKey(winreg.HKEY_CURRENT_USER, base + suffix) as k:
                winreg.SetValueEx(k, "", 0, winreg.REG_SZ, value)
        if has_thumb:
            overlay = OVERLAY_ICONS.get(extension)
            if overlay:
                with winreg.CreateKey(winreg.HKEY_CURRENT_USER, base) as k:
                    winreg.SetValueEx(k, "TypeOverlay", 0, winreg.REG_SZ,
                                      "%s,0" % os.path.join(HERE, "assets", overlay))
            with winreg.CreateKey(
                    winreg.HKEY_CURRENT_USER,
                    base + r"\shellex\%s" % THUMBNAIL_HANDLER_GUID) as k:
                winreg.SetValueEx(k, "", 0, winreg.REG_SZ, THUMBNAIL_CLSID)
        with winreg.CreateKey(winreg.HKEY_CURRENT_USER,
                             r"Software\Classes\%s\OpenWithProgids" % extension) as k:
            if prog_id != PROG_ID:
                try:
                    winreg.DeleteValue(k, PROG_ID)
                except FileNotFoundError:
                    pass
            winreg.SetValueEx(k, prog_id, 0, winreg.REG_NONE, b"")

    _notify_shell()
    print("등록 완료. PDF/AI/EPS/HWP/HWPX/EPUB 파일의 '연결 프로그램'에 '%s'가 보입니다." % APP_NAME)
    if has_thumb:
        print("탐색기 썸네일 핸들러 등록 완료:", thumbnail_dll)
    print("명령:", command)


def unregister():
    for prog_id in (*[item[1] for item in FILE_TYPES], LEGACY_PROG_ID):
        try:
            with winreg.OpenKey(
                    winreg.HKEY_CURRENT_USER,
                    r"Software\Classes\%s" % prog_id,
                    0, winreg.KEY_SET_VALUE) as k:
                winreg.DeleteValue(k, "TypeOverlay")
        except FileNotFoundError:
            pass
        for path in (
                r"Software\Classes\%s\shellex\%s" % (prog_id, THUMBNAIL_HANDLER_GUID),
                r"Software\Classes\%s\shellex" % prog_id,
                r"Software\Classes\%s\DefaultIcon" % prog_id,
                r"Software\Classes\%s\shell\open\command" % prog_id,
                r"Software\Classes\%s\shell\open" % prog_id,
                r"Software\Classes\%s\shell" % prog_id,
                r"Software\Classes\%s" % prog_id):
            try:
                winreg.DeleteKey(winreg.HKEY_CURRENT_USER, path)
            except FileNotFoundError:
                pass
        for extension in EXTENSIONS:
            try:
                with winreg.OpenKey(
                        winreg.HKEY_CURRENT_USER,
                        r"Software\Classes\%s\OpenWithProgids" % extension,
                        0, winreg.KEY_SET_VALUE) as k:
                    winreg.DeleteValue(k, prog_id)
            except FileNotFoundError:
                pass
    for path in (
            r"Software\Classes\CLSID\%s\InprocServer32" % THUMBNAIL_CLSID,
            r"Software\Classes\CLSID\%s" % THUMBNAIL_CLSID):
        try:
            winreg.DeleteKey(winreg.HKEY_CURRENT_USER, path)
        except FileNotFoundError:
            pass
    _notify_shell()
    print("등록 해제 완료.")


if __name__ == "__main__":
    if "--unregister" in sys.argv:
        unregister()
    else:
        register()
