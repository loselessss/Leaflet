"""사용자 설정 — ~/.spdf.json (최근 파일/즐겨찾기 등)."""

import json
import math
import tempfile
import os
import time
from pathlib import Path
from .zoom_limits import MAX_SAVED_ZOOM

PATH = os.path.expanduser("~/.spdf.json")
_OLD_PATH = os.path.expanduser("~/.pdfeditor.json")  # 이전 설정 경로(호환용)
MAX_RECENT = 30
DEFAULT_THUMBNAIL_WIDTH = 160
MIN_THUMBNAIL_WIDTH = 96
MAX_THUMBNAIL_WIDTH = 480
AUTOMATIC_UPDATE_INTERVAL_SECONDS = 24 * 60 * 60
UI_LANGUAGES = ("en", "ko")
DEFAULT_UI_LANGUAGE = "en"
SIDEBAR_MODES = ("none", "thumbnails", "bookmarks")
DEFAULT_SIDEBAR_MODE = "thumbnails"
PRINT_DUPLEX_MODES = ("simplex", "long", "short")
DEFAULT_PRINT_DUPLEX_MODE = "simplex"
RENDER_BACKENDS = ("auto", "gpu", "cpu")
DEFAULT_RENDER_BACKEND = "auto"
_render_worker_limit = None


def initialize_render_worker_limit():
    """Choose the standalone worker ceiling once in this installation's local data."""
    global _render_worker_limit
    if _render_worker_limit is not None:
        return _render_worker_limit

    from .paths import user_data_dir

    def stored_limit(path):
        try:
            value = int(path.read_text(encoding="ascii"))
        except (OSError, ValueError):
            return None
        return value if 1 <= value <= 8 else None

    try:
        path = Path(user_data_dir()) / "render-worker-limit"
    except OSError:
        path = None
    saved = stored_limit(path) if path is not None else None
    if saved is not None:
        _render_worker_limit = saved
        return saved

    limit = max(1, min(8, (os.cpu_count() or 1) // 2))
    if path is not None:
        temporary = None
        try:
            with tempfile.NamedTemporaryFile(mode="w", encoding="ascii", dir=path.parent,
                                             prefix=".render-workers-", delete=False) as stream:
                temporary = Path(stream.name)
                stream.write(f"{limit}\n")
            try:
                # Publish the complete value once even if the reader and editor
                # are opening in separate processes at the same time.
                if os.name == "nt":
                    os.rename(temporary, path)
                else:
                    os.link(temporary, path)
            except FileExistsError:
                saved = stored_limit(path)
                if saved is not None:
                    limit = saved
                else:
                    os.replace(temporary, path)
        except OSError:
            pass  # Keep the chosen ceiling for this process if local data is read-only.
        finally:
            if temporary is not None:
                try:
                    temporary.unlink(missing_ok=True)
                except OSError:
                    pass
    _render_worker_limit = limit
    return limit


def render_worker_limit():
    return _render_worker_limit


def _load():
    # 현재 설정이 없으면 이전 경로의 설정을 한 번만 가져온다.
    if not os.path.exists(PATH) and os.path.exists(_OLD_PATH):
        try:
            os.rename(_OLD_PATH, PATH)
        except OSError:
            pass
    try:
        with open(PATH, encoding="utf-8") as f:
            return json.load(f)
    except Exception:
        # 파일이 없거나 깨졌으면 새로 시작 — 설정 파일 때문에 앱이 못 뜨면 안 된다.
        return {}


def _save(data):
    # On Windows mkstemp may retry access denial as a name collision
    # thousands of times on the UI thread before the first PDF paint.
    temporary = os.path.join(os.path.dirname(os.path.abspath(PATH)),
                             f".spdf-settings-{os.urandom(16).hex()}.tmp")
    fd = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as stream:
            json.dump(data, stream, ensure_ascii=False, indent=1)
        os.replace(temporary, PATH)
    finally:
        if os.path.exists(temporary):
            os.remove(temporary)


def _temporary_file_roots():
    roots = [tempfile.gettempdir(), os.environ.get("TEMP"), os.environ.get("TMP")]
    local = os.environ.get("LOCALAPPDATA")
    if local:
        roots.extend(os.path.join(local, *parts) for parts in (
            ("Temp",), ("Microsoft", "Windows", "INetCache"),
            ("Microsoft", "Windows", "Temporary Internet Files")))
    windows = os.environ.get("WINDIR")
    if windows:
        roots.append(os.path.join(windows, "Temp"))
    return tuple(os.path.normcase(os.path.abspath(root)) for root in roots if root)


def _is_temporary_file(path, roots):
    normalized = os.path.normcase(os.path.abspath(path))
    return any(normalized == root or normalized.startswith(root.rstrip(os.sep) + os.sep)
               for root in roots)


def _recent_non_temporary(paths, roots=None):
    if roots is None:
        roots = _temporary_file_roots()
    return [path for path in paths
            if isinstance(path, str) and not _is_temporary_file(path, roots)]


def recent_files():
    # Filter older settings too, without making opening a menu write settings.
    return _recent_non_temporary(_load().get("recent", []))[:MAX_RECENT]


def _prune_home_previews(data):
    from .scene_disk_cache import prune_thumbnails
    prune_thumbnails(_recent_non_temporary(data.get("recent", []))[:MAX_RECENT] + data.get("favorites", []))


def trim_recent_files():
    """Apply the current history limit once, without changing favorites."""
    data = _load()
    recent = _recent_non_temporary(data.get("recent", []))[:MAX_RECENT]
    if data.get("recent", []) != recent:
        data["recent"] = recent
        _save(data)
        _prune_home_previews(data)


def push_recent(path):
    path = os.path.abspath(path)
    d = _load()
    roots = _temporary_file_roots()
    recent = _recent_non_temporary(d.get("recent", []), roots)
    if _is_temporary_file(path, roots):
        if recent != d.get("recent", []):
            d["recent"] = recent
            _save(d)
            _prune_home_previews(d)
        return
    rest = [p for p in recent
            if os.path.normcase(p) != os.path.normcase(path)]
    d["recent"] = [path] + rest[:MAX_RECENT - 1]
    _save(d)
    _prune_home_previews(d)


def remove_recent(path):
    d = _load()
    d["recent"] = [p for p in d.get("recent", [])
                   if os.path.normcase(p) != os.path.normcase(path)]
    _save(d)
    _prune_home_previews(d)


def clear_recent():
    d = _load()
    d["recent"] = []
    _save(d)
    _prune_home_previews(d)


def remove_file_entry(path):
    """Remove only a list entry from both lists in one atomic settings write."""
    target = os.path.normcase(os.path.abspath(path))
    data = _load()
    for key in ("recent", "favorites"):
        data[key] = [p for p in data.get(key, [])
                     if os.path.normcase(os.path.abspath(p)) != target]
    _save(data)
    _prune_home_previews(data)


# --- 사용자 인터페이스 언어 -------------------------------------------

def ui_language():
    data = _load()
    value = data.get("ui_language")
    if value is None:
        value = _installer_ui_language()
    value = str(value or DEFAULT_UI_LANGUAGE).lower()
    return value if value in UI_LANGUAGES else DEFAULT_UI_LANGUAGE


def _installer_ui_language():
    """Return the language selected in the Windows installer, if available."""
    if os.name != "nt":
        return None
    try:
        import winreg
        for hive in (winreg.HKEY_CURRENT_USER, winreg.HKEY_LOCAL_MACHINE):
            try:
                with winreg.OpenKey(hive, r"Software\sPDF") as key:
                    value, _kind = winreg.QueryValueEx(key, "UILanguage")
                    return str(value).lower()
            except OSError:
                continue
    except (ImportError, OSError):
        pass
    return None


def set_ui_language(language):
    normalized = str(language).lower()
    if normalized not in UI_LANGUAGES:
        return False
    d = _load()
    d["ui_language"] = normalized
    _save(d)
    return True


def theme_mode():
    mode = _load().get("theme_mode", "system")
    return mode if mode in ("system", "light", "dark") else "system"


def document_night():
    return _load().get("document_night", True) is True


def set_document_night(enabled):
    data = _load()
    data["document_night"] = bool(enabled)
    _save(data)


def set_theme_mode(mode, *, document=None):
    if mode not in ("system", "light", "dark"):
        return False
    data = _load()
    data["theme_mode"] = mode
    if document is not None:
        data['document_night'] = bool(document)
    _save(data)
    return True


def startup_workspace():
    mode = _load().get("startup_workspace", "reader")
    return mode if mode in ("reader", "editor") else "reader"


def set_startup_workspace(mode):
    if mode not in ("reader", "editor"):
        return False
    data = _load()
    data["startup_workspace"] = mode
    _save(data)
    return True


def render_backend():
    override = os.environ.get("LEAFLET_RENDER_BACKEND", "").lower()
    if override in RENDER_BACKENDS:
        return override
    mode = str(_load().get("render_backend", DEFAULT_RENDER_BACKEND)).lower()
    return mode if mode in RENDER_BACKENDS else DEFAULT_RENDER_BACKEND


def set_render_backend(mode):
    normalized = str(mode).lower()
    if normalized not in RENDER_BACKENDS:
        return False
    if os.environ.get("LEAFLET_RENDER_BACKEND", "").lower() in RENDER_BACKENDS:
        # A comparison launcher keeps renderer choices local to its process.
        os.environ["LEAFLET_RENDER_BACKEND"] = normalized
        return True
    data = _load()
    data["render_backend"] = normalized
    _save(data)
    return True


def cpu_display_color():
    mode = _load().get("display_color")
    return mode if mode in ("rgb", "cmyk") else "auto"


def set_cpu_display_color(mode):
    if mode not in ("rgb", "cmyk", "auto"):
        raise ValueError("Invalid CPU display color")
    data = _load()
    data["display_color"] = mode
    _save(data)


TAB_BADGE_MODES = ("color_device", "color", "device", "mode_device", "none")
DEFAULT_TAB_BADGE_MODE = "color_device"


def tab_badge_mode():
    value = _load().get("tab_badge_mode", DEFAULT_TAB_BADGE_MODE)
    return value if value in TAB_BADGE_MODES else DEFAULT_TAB_BADGE_MODE


def set_tab_badge_mode(mode):
    if mode not in TAB_BADGE_MODES:
        raise ValueError("Invalid tab badge mode")
    data = _load()
    data["tab_badge_mode"] = mode
    _save(data)


def render_diagnostics():
    return bool(_load().get("render_diagnostics", False))


def gpu_cpu_preview():
    return _load().get("gpu_cpu_preview") is True


def set_gpu_cpu_preview(enabled):
    data = _load()
    data["gpu_cpu_preview"] = bool(enabled)
    _save(data)


DISK_CACHE_SIZES = (0, 50, 100, 250, 500, 1024, 2048)
DEFAULT_DISK_CACHE_MB = 1024
RENDER_CACHE_SIZES = (0, 256, 512, 1024, 2048)


def render_cache_mb():
    value = _load().get("render_cache_mb", 0)
    return value if type(value) is int and value in RENDER_CACHE_SIZES else 0


def set_render_cache_mb(value):
    if type(value) is not int or value not in RENDER_CACHE_SIZES:
        raise ValueError("Unsupported render cache size")
    data = _load()
    data["render_cache_mb"] = value
    _save(data)


def disk_cache_mb():
    value = _load().get("disk_cache_mb", DEFAULT_DISK_CACHE_MB)
    return value if type(value) is int and value in DISK_CACHE_SIZES else DEFAULT_DISK_CACHE_MB


def set_disk_cache_mb(value):
    if type(value) is not int or value not in DISK_CACHE_SIZES:
        raise ValueError("Unsupported disk cache size")
    data = _load()
    data["disk_cache_mb"] = value
    _save(data)


def set_render_diagnostics(enabled):
    data = _load()
    data["render_diagnostics"] = bool(enabled)
    _save(data)
    return True


# --- 문서 보기 ----------------------------------------------------------

def thumbnail_width():
    try:
        width = int(_load().get("thumbnail_width", DEFAULT_THUMBNAIL_WIDTH))
    except (TypeError, ValueError):
        width = DEFAULT_THUMBNAIL_WIDTH
    return max(MIN_THUMBNAIL_WIDTH, min(width, MAX_THUMBNAIL_WIDTH))


def set_thumbnail_width(width):
    width = max(MIN_THUMBNAIL_WIDTH,
                min(int(width), MAX_THUMBNAIL_WIDTH))
    d = _load()
    d["thumbnail_width"] = width
    _save(d)


def object_snapping():
    return bool(_load().get("object_snapping", True))


def set_object_snapping(enabled):
    data = _load()
    data["object_snapping"] = bool(enabled)
    _save(data)


def sidebar_mode():
    mode = str(_load().get("sidebar_mode", DEFAULT_SIDEBAR_MODE)).lower()
    return mode if mode in SIDEBAR_MODES else DEFAULT_SIDEBAR_MODE


def set_sidebar_mode(mode):
    normalized = str(mode).lower()
    if normalized not in SIDEBAR_MODES:
        return False
    d = _load()
    d["sidebar_mode"] = normalized
    _save(d)
    return True


# --- 인쇄 --------------------------------------------------------------

def print_duplex_mode():
    mode = str(_load().get(
        "print_duplex_mode", DEFAULT_PRINT_DUPLEX_MODE)).lower()
    return mode if mode in PRINT_DUPLEX_MODES else DEFAULT_PRINT_DUPLEX_MODE


def set_print_duplex_mode(mode):
    normalized = str(mode).lower()
    if normalized not in PRINT_DUPLEX_MODES:
        return False
    data = _load()
    data["print_duplex_mode"] = normalized
    _save(data)
    return True


def _position_key(path):
    return os.path.abspath(PATH) + ".positions.sqlite3", os.path.normcase(os.path.abspath(path))


def reading_position(path):
    import sys
    database, key = _position_key(path)
    client = sys.modules.get(__package__ + ".session_client")
    if client:
        pending = client.pending_position(database, key)
        if pending is not None:
            return pending
    if os.path.isfile(database):
        from .session_worker import read_position
        return _clean_reading_position(read_position(database, key))
    positions = _load().get("reading_positions", {})
    return _clean_reading_position(positions.get(key)) if isinstance(positions, dict) else None


def _clean_reading_position(value):
    try:
        state = {"page": max(0, int(value["page"])),
                 "zoom": float(value["zoom"]),
                 "horizontal": float(value.get("horizontal", 0)),
                 "vertical": float(value.get("vertical", 0)),
                 "two_page": bool(value.get("two_page", False))}
        if not all(math.isfinite(state[k]) for k in
                   ("zoom", "horizontal", "vertical")):
            return None
        state["zoom"] = max(0.1, min(MAX_SAVED_ZOOM, state["zoom"]))
        for key in ("horizontal", "vertical"):
            state[key] = max(0.0, min(1.0, state[key]))
        return state
    except (KeyError, TypeError, ValueError, OverflowError):
        return None


def set_reading_position(path, state):
    state = _clean_reading_position(state)
    if state is not None:
        from .session_client import save_position
        return save_position(*_position_key(path), state)


def favorites():
    return list(_load().get("favorites", []))


def is_favorite(path):
    path = os.path.normcase(os.path.abspath(path))
    return any(os.path.normcase(p) == path for p in favorites())


def add_favorite(path):
    path = os.path.abspath(path)
    d = _load()
    favs = [p for p in d.get("favorites", [])
            if os.path.normcase(p) != os.path.normcase(path)]
    d["favorites"] = favs + [path]
    _save(d)


def remove_favorite(path):
    d = _load()
    d["favorites"] = [p for p in d.get("favorites", [])
                      if os.path.normcase(p) != os.path.normcase(path)]
    _save(d)
    _prune_home_previews(d)


# --- OCR 엔진 선택 ------------------------------------------------------
# "rapidocr": 기본(가벼운 CPU, 한글+영문). "vl": PaddleOCR-VL(고품질 AI,
# 모델 수 GB·GPU 권장). vl은 모델이 실제로 설치돼 있을 때만 유효하다.

OCR_ENGINES = ("rapidocr", "vl")


def ocr_engine():
    e = _load().get("ocr_engine", "rapidocr")
    return e if e in OCR_ENGINES else "rapidocr"


def set_ocr_engine(engine):
    if engine not in OCR_ENGINES:
        return
    d = _load()
    d["ocr_engine"] = engine
    _save(d)


# --- 자동 업데이트 확인 ------------------------------------------------

def silent_install_enabled():
    return _load().get("silent_install", False) is True


def set_silent_install_enabled(enabled):
    data = _load()
    data["silent_install"] = bool(enabled)
    _save(data)


def automatic_update_check_due(now=None):
    """마지막 자동 확인으로부터 24시간이 지났는지 반환한다."""
    current = time.time() if now is None else float(now)
    try:
        last = float(_load().get("last_automatic_update_check", 0))
    except (TypeError, ValueError):
        return True
    # 시스템 시간이 과거로 크게 보정된 경우에도 확인이 영구히 막히지 않게 한다.
    return last <= 0 or current < last or \
        current - last >= AUTOMATIC_UPDATE_INTERVAL_SECONDS


def next_update_delay_ms(now=None):
    current = time.time() if now is None else float(now)
    try:
        last = float(_load().get("last_automatic_update_check", 0))
    except (TypeError, ValueError):
        return 5000
    if not (0 < last <= current):
        return 5000
    return max(5000, int((last + AUTOMATIC_UPDATE_INTERVAL_SECONDS - current) * 1000 + 1))


def mark_automatic_update_check(now=None):
    """자동 업데이트 확인을 시작한 시각을 기록한다."""
    current = time.time() if now is None else float(now)
    d = _load()
    d["last_automatic_update_check"] = current
    _save(d)
