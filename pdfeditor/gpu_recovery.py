"""Offer a one-launch CPU recovery after an interrupted GPU session."""
import os
from pathlib import Path
from uuid import uuid4

from PyQt5.QtCore import QLockFile
from PyQt5.QtWidgets import QMessageBox

from . import settings
from .i18n import localize
from .paths import user_data_dir


def _lock(path):
    lock = QLockFile(str(path))
    # A live reader can stay open for days. Only a dead owner is stale.
    lock.setStaleLockTime(0)
    return lock


def ask_cpu():
    return QMessageBox.question(
        None, localize("Rendering recovery", "렌더링 복구"),
        localize("Leaflet closed unexpectedly while GPU rendering was active. "
                 "Use CPU rendering for this session?",
                 "GPU 렌더링을 사용하던 중 Leaflet이 비정상 종료되었습니다.\n"
                 "이번에는 CPU 렌더링으로 실행할까요?"),
        QMessageBox.Yes | QMessageBox.No, QMessageBox.Yes) == QMessageBox.Yes


class GpuSession:
    def __init__(self, directory):
        self.directory = Path(directory)
        self.lock = _lock(self.directory / ("gpu-" + uuid4().hex + ".lock"))
        self.views = set()
        self.closed = False

    def recover(self):
        interrupted = False
        scan = _lock(self.directory / "recovery-scan.lock")
        if not scan.tryLock(0):
            return
        try:
            for path in self.directory.glob("gpu-*.lock"):
                previous = _lock(path)
                if path.exists() and previous.tryLock(0):
                    previous.unlock()
                    interrupted = True
        finally:
            scan.unlock()
        if interrupted and settings.render_backend() != "cpu" and ask_cpu():
            os.environ["LEAFLET_RENDER_BACKEND"] = "cpu"

    def watch(self, view):
        key = object()
        view.render_device_changed.connect(lambda device: self.update(key, device == "gpu"))
        view.destroyed.connect(lambda: self.update(key, False))
        self.update(key, view.render_device == "gpu" or view._d2d_hardware_requested)

    def update(self, key, enabled):
        if self.closed:
            return
        if enabled:
            self.views.add(key)
            if not self.lock.isLocked():
                self.lock.tryLock(0)
        else:
            self.views.discard(key)
            if not self.views and self.lock.isLocked():
                self.lock.unlock()

    def close(self):
        self.closed = True
        if self.lock.isLocked():
            self.lock.unlock()


def install(app):
    try:
        session = GpuSession(user_data_dir())
        session.recover()
    except OSError:
        return
    app._gpu_session = session
    app.aboutToQuit.connect(session.close)
