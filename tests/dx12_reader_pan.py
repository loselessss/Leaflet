"""Run the native reader in isolation so a Windows access violation fails the parent test."""
import ctypes
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import time
from unittest.mock import patch

from PyQt5.QtCore import Qt
from PyQt5.QtWidgets import QApplication

from pdfeditor import settings
from pdfeditor.core import Document
from pdfeditor.native_scene_service import close_scene_services
from pdfeditor.reader_view import ReaderPageView


def exercise(app, pdf):
    dll = ctypes.CDLL(str(Path("native/bin/spdf_d2d_renderer.dll").resolve()))
    blocked = dll.spdf_gpu_blocked_d2d_accesses
    blocked.argtypes = []
    doc = Document(pdf, read_only=True)
    view = ReaderPageView()
    view.setAttribute(Qt.WA_DontShowOnScreen)
    view.setAttribute(Qt.WA_ShowWithoutActivating)
    view.setGeometry(-24000, -24000, 1280, 800)
    view.winId()
    view.show()

    def pump():
        app.processEvents()
        view._ensure_gpu()
        view.viewport().update()
        time.sleep(.035)

    try:
        view.render_document(doc, [0], 0)
        deadline = time.monotonic() + 45
        while 0 not in view._gpu_presented_pages:
            if time.monotonic() > deadline:
                raise AssertionError("No GPU page presented")
            pump()
        for i, zoom in enumerate((1, 3, 6, 16, 32, 2, .5, 4, 8, 1)):
            view._start_zoom_animation(zoom)
            for j in range(6):
                for bar in (view.horizontalScrollBar(), view.verticalScrollBar()):
                    bar.setValue(int(bar.maximum() * ((37*j + 17*i) % 101) / 100))
                pump()
                pump()
            # _gpu_surface is the OpenGL widget. Both DirectX backends share
            # the historical _d2d_surface handle.
            if view._d2d_surface is None or view.render_device != "gpu" or blocked():
                raise AssertionError(f"zoom={zoom} D2D attempts={blocked()} "
                                     f"device={view.render_device} error={view._backend_failure}")
    finally:
        view.clear()
        view.close()
        doc.close()
        app.processEvents()
        close_scene_services()
    if blocked():
        raise AssertionError(f"D2D access during teardown: {blocked()}")


if __name__ == "__main__":
    app = QApplication([])
    app.setQuitOnLastWindowClosed(False)
    with TemporaryDirectory() as cfg, patch("pdfeditor.settings.PATH", str(Path(cfg)/"settings.json")), \
            patch("pdfeditor.paths.user_data_dir", return_value=cfg):
        settings.set_disk_cache_mb(0)
        settings.initialize_render_worker_limit()
        exercise(app, sys.argv[1])
