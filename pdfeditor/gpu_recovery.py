"""Offer a one-launch CPU recovery after an interrupted GPU session."""
import json
import os
from pathlib import Path
import sys
from uuid import uuid4

from PyQt5.QtCore import QLockFile
from PyQt5.QtWidgets import QMessageBox

from . import settings
from .i18n import localize
from .meta import APP_VERSION
from .paths import user_data_dir


def _lock(path):
    lock = QLockFile(str(path))
    # A live reader can stay open for days. Only a dead owner is stale.
    lock.setStaleLockTime(0)
    return lock


def _meta_path(lock_path):
    return Path(lock_path).with_suffix(".meta")


def _runtime_identity():
    executable = Path(sys.executable)
    try:
        resolved = str(executable.resolve())
        stat = executable.stat()
        size, mtime_ns = stat.st_size, stat.st_mtime_ns
    except OSError:
        resolved = str(executable)
        size = mtime_ns = None
    return {
        "version": APP_VERSION,
        "executable": os.path.normcase(resolved),
        "size": size,
        "mtime_ns": mtime_ns,
    }


def _read_meta(path):
    try:
        data = json.loads(Path(path).read_text(encoding="utf-8"))
        return data if isinstance(data, dict) else None
    except (OSError, ValueError):
        return None


def _has_pending_update_handoff(directory):
    updates = Path(directory) / "update-sessions"
    try:
        return updates.is_dir() and any(updates.glob("*/ready"))
    except OSError:
        return False


def ask_cpu():
    return QMessageBox.question(
        None, localize('Rendering recovery', context='gpu_recovery'),
        localize('Leaflet closed unexpectedly while GPU rendering was active. Use CPU rendering for this session?', context='gpu_recovery'),
        QMessageBox.Yes | QMessageBox.No, QMessageBox.Yes) == QMessageBox.Yes


class GpuSession:
    def __init__(self, directory, *, identity=None):
        self.directory = Path(directory)
        self.identity = dict(_runtime_identity() if identity is None else identity)
        self.lock_path = self.directory / ("gpu-" + uuid4().hex + ".lock")
        self.meta_path = _meta_path(self.lock_path)
        self.lock = _lock(self.lock_path)
        self.views = set()
        self._view_keys = {}
        self.closed = False

    def recover(self):
        interrupted = False
        update_handoff = _has_pending_update_handoff(self.directory)
        scan = _lock(self.directory / "recovery-scan.lock")
        if not scan.tryLock(0):
            return
        try:
            for path in self.directory.glob("gpu-*.lock"):
                previous = _lock(path)
                if path.exists() and previous.tryLock(0):
                    meta_path = _meta_path(path)
                    meta = _read_meta(meta_path)
                    previous.unlock()
                    try:
                        meta_path.unlink(missing_ok=True)
                    except OSError:
                        pass
                    if not update_handoff and meta == self.identity:
                        interrupted = True
            for meta_path in self.directory.glob("gpu-*.meta"):
                if not meta_path.with_suffix(".lock").exists():
                    try:
                        meta_path.unlink(missing_ok=True)
                    except OSError:
                        pass
        finally:
            scan.unlock()
        if interrupted and settings.render_backend() != "cpu" and ask_cpu():
            os.environ["LEAFLET_RENDER_BACKEND"] = "cpu"

    def watch(self, view):
        key = object()
        view_id = id(view)
        self._view_keys[view_id] = key
        view.render_device_changed.connect(lambda device: self.update(key, device == "gpu"))
        view.destroyed.connect(lambda _obj=None, k=key, vid=view_id: self._release_watched(vid, k))
        self.update(key, view.render_device == "gpu" or view._d2d_hardware_requested)

    def unwatch(self, view):
        key = self._view_keys.pop(id(view), None)
        if key is not None:
            self.update(key, False)

    def _release_watched(self, view_id, key):
        if self._view_keys.get(view_id) is key:
            self._view_keys.pop(view_id, None)
        self.update(key, False)

    def _acquire_lock(self):
        if self.lock.isLocked():
            return
        try:
            self.directory.mkdir(parents=True, exist_ok=True)
            self.meta_path.write_text(
                json.dumps(self.identity, sort_keys=True), encoding="utf-8")
        except OSError:
            pass
        if not self.lock.tryLock(0):
            try:
                self.meta_path.unlink(missing_ok=True)
            except OSError:
                pass

    def _release_lock(self):
        if self.lock.isLocked():
            self.lock.unlock()
        try:
            self.meta_path.unlink(missing_ok=True)
        except OSError:
            pass

    def update(self, key, enabled):
        if self.closed:
            return
        if enabled:
            self.views.add(key)
            self._acquire_lock()
        else:
            self.views.discard(key)
            if not self.views:
                self._release_lock()

    def on_commit_data(self, _manager=None):
        """Release the session lock when Windows/installers end the session."""
        self.close()

    def close(self):
        self.closed = True
        self.views.clear()
        self._view_keys.clear()
        self._release_lock()


def install(app):
    try:
        session = GpuSession(user_data_dir())
        session.recover()
    except OSError:
        return
    app._gpu_session = session
    app.aboutToQuit.connect(session.close)
    app.commitDataRequest.connect(session.on_commit_data)
