"""One-shot, per-user Windows update handoff. Never overwrite a source PDF."""
import ctypes
import hashlib
import json
import os
from pathlib import Path
import shutil
import tempfile

from .paths import user_data_dir


class _Blob(ctypes.Structure):
    _fields_ = [("size", ctypes.c_uint32), ("data", ctypes.c_void_p)]


def protect(data, decrypt=False):
    if not data or len(data) > 0xffffffff:
        raise ValueError("Invalid session data size")
    raw = ctypes.c_char_p(data)
    source = _Blob(len(data), ctypes.cast(raw, ctypes.c_void_p))
    result = _Blob()
    api = ctypes.windll.crypt32
    call = api.CryptUnprotectData if decrypt else api.CryptProtectData
    if not call(ctypes.byref(source), None, None, None, None, 1, ctypes.byref(result)):
        raise ctypes.WinError()
    try:
        return ctypes.string_at(result.data, result.size)
    finally:
        ctypes.windll.kernel32.LocalFree(ctypes.c_void_p(result.data))


def _digest(path):
    with open(path, "rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def save_handoff(folder, item, data):
    folder = Path(folder)
    if item is None:
        manifest = folder / "manifest"
        manifest.write_bytes(protect(data))
        manifest.rename(folder / "ready")
        return
    (folder / item["snapshot"]).write_bytes(protect(data))
    if "digest_path" in item:
        return _digest(item["digest_path"])


def capture(windows, active):
    from .session_client import handoff
    root = Path(user_data_dir()) / "update-sessions"
    root.mkdir(parents=True, exist_ok=True)
    folder = Path(tempfile.mkdtemp(dir=root))
    records = []
    try:
        for wi, window in enumerate(windows):
            tabs = window._tabs
            record = dict(mode=window.workspace_mode, geometry=bytes(window.saveGeometry()).hex(),
                          active=window is active, selected=tabs.currentIndex(), tabs=[])
            for i in range(tabs.count()):
                tab = tabs.widget(i)
                commit = getattr(tab, "_commit_inline_text", None)
                if commit and not commit():
                    raise ValueError("Finish the active edit before updating.")
                doc = getattr(tab, "doc", None)
                path = getattr(doc, "path", None) or getattr(tab, "_opening_path", None)
                if not path or getattr(tab, "_loading_preview", False):
                    raise ValueError("Wait for all documents to finish loading.")
                item = dict(path=os.path.abspath(path), sidebar=getattr(tab, "_sidebar_mode", None))
                if getattr(tab, "_view_ready", False) and hasattr(tab, "capture_view_state"):
                    item["view"] = tab.capture_view_state()
                if hasattr(tab, "_viewer_splitter"):
                    item["sizes"] = tab._viewer_splitter.sizes()
                if getattr(tab, "_dirty", False):
                    if not hasattr(doc, "snapshot") or getattr(doc, "password_protected", False):
                        raise ValueError("Save this document first: " + str(path))
                    item["snapshot"] = f"{wi}-{i}.bin"
                    request = {"snapshot": item["snapshot"]}
                    if doc.annotations_in_pdf:
                        store = doc._annotation_store
                        item["journal"] = store.operations[:store.cursor]
                        request["digest_path"] = str(doc._snapshot.path)
                    data = doc.snapshot()
                    digest = handoff(folder, request, data)
                    if digest is not None:
                        item["digest"] = digest
                    stat = os.stat(path)
                    item["source"] = [stat.st_size, stat.st_mtime_ns]
                record["tabs"].append(item)
            records.append(record)
        handoff(folder, None, json.dumps(records).encode())
        return folder
    except Exception:
        shutil.rmtree(folder, ignore_errors=True)
        raise


def restore(window):
    root = Path(user_data_dir()) / "update-sessions"
    if not root.exists():
        return
    for pending in sorted(root.glob("*/ready")):
        from .app import new_window, DocumentTab
        from .core import Document
        from PyQt5.QtWidgets import QMessageBox
        folder = pending.parent
        claimed = folder / "restoring"
        try:
            pending.rename(claimed)
        except OSError:
            continue
        try:
            records = json.loads(protect(claimed.read_bytes(), True))
            focused = None
            used = False
            for record in records:
                if not used and record["mode"] == window.workspace_mode and not window._tabs.count():
                    target = window
                    used = True
                else:
                    target = new_window(force_new=True, updates_enabled=window.updates_enabled,
                                        workspace_mode=record["mode"], standalone=True)
                target.restoreGeometry(bytes.fromhex(record["geometry"]))
                if record["active"]:
                    focused = target
                selected = None
                for i, item in enumerate(record["tabs"]):
                    path = item["path"]
                    if "snapshot" in item:
                        stat = os.stat(path)
                        if [stat.st_size, stat.st_mtime_ns] != item["source"]:
                            raise ValueError("Original file changed: " + path)
                        data = protect((folder / item["snapshot"]).read_bytes(), True)
                        reader = target.workspace_mode == "reader"
                        doc = Document(path, read_only=target.read_only, isolated=True,
                                       annotations_enabled=target.annotations_enabled,
                                       annotations_in_pdf=reader, disk_render_cache=False)
                        try:
                            if reader:
                                store = doc._annotation_store
                                if _digest(doc._snapshot.path) != item["digest"]:
                                    raise ValueError("Original PDF changed: " + path)
                                store.operations = item["journal"]
                                recovered = store.rebuild(lambda: doc._open(doc._snapshot.path, None),
                                                          len(store.operations))
                            else:
                                import pymupdf
                                recovered = pymupdf.open("pdf", data)
                            doc._doc.close()
                            doc._doc = recovered
                            doc._edited_since_open = True
                        except Exception:
                            doc.close()
                            raise
                        tab = DocumentTab(target)
                        target._connect_tab(tab)
                        target._tabs.addTab(tab, os.path.basename(path))
                        target._tabs.setCurrentWidget(tab)
                        target._show_tabs()
                        tab._pending_view_state = item.get("view")
                        tab._set_document(doc, path)
                        tab.mark_dirty()
                        target._sync_tab_title(tab)
                        if target.workspace_mode == "editor":
                            tab.open_page_editor()
                    else:
                        if not os.path.isfile(path):
                            continue
                        tab = target.open_in_tab(path)
                        tab._pending_view_state = item.get("view")
                    if item["sidebar"] and hasattr(tab, "set_sidebar_mode"):
                        tab.set_sidebar_mode(item["sidebar"], persist=False)
                    if "sizes" in item:
                        tab._viewer_splitter.setSizes(item["sizes"])
                    if i == record["selected"]:
                        selected = tab
                if selected is not None:
                    target._tabs.setCurrentWidget(selected)
            if focused is not None:
                focused.raise_()
                focused.activateWindow()
        except Exception as exc:
            claimed.rename(pending)
            QMessageBox.warning(window, "Leaflet", f"{exc}\nSession backup retained: {folder}")
            return
        shutil.rmtree(folder, ignore_errors=True)
        return

