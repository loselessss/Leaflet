"""Client for rendering PDF previews and visible tiles in a headless process."""
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import weakref

from PyQt5.QtCore import QObject, Qt, QTimer, pyqtSignal

from .ocr_page_source import renderer_command
from .paths import is_frozen, resource

MAX_REPLY_BYTES = 16 * 1024 * 1024
_executor = ThreadPoolExecutor(max_workers=4, thread_name_prefix="leaflet-pdf-raster")


def _line(value):
    return json.dumps(value).encode() + b"\n"


class _Session:
    def __init__(self, document, color_mode):
        self.directory = TemporaryDirectory(prefix="leaflet-reader-raster-", ignore_cleanup_errors=True)
        path = str(Path(self.directory.name) / "document.pdf")
        try:
            password = document.write_raster_snapshot(path)
        except Exception:
            self.directory.cleanup()
            raise
        self.initial = dict(path=path, password=password, max_page_bytes=MAX_REPLY_BYTES,
                            color_mode=color_mode)
        self.process = None
        self.cancelled = False

    def render(self, page, zoom, clip):
        if self.cancelled:
            raise OSError("PDF raster worker cancelled")
        if self.process is None:
            command = [sys.executable, "--ocr-render-worker"] if is_frozen() else renderer_command()
            # Restrict inheritance to the pipes. Qt's Windows process launcher
            # can also pass on MuPDF's live source-file handle.
            self.process = subprocess.Popen(
                command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                close_fds=True, cwd=resource(), env=dict(os.environ, PYINSTALLER_RESET_ENVIRONMENT="1"),
                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
            )
            if self.cancelled:
                self.cancel()
                raise OSError("PDF raster worker cancelled")
            self.process.stdin.write(_line(self.initial))
        request = dict(page=page, zoom=zoom)
        if clip is not None:
            request["clip"] = clip
        self.process.stdin.write(_line(request))
        self.process.stdin.flush()
        header = self.process.stdout.readline(4096)
        if not header.endswith(b"\n"):
            raise OSError("PDF raster worker returned no page")
        info = json.loads(header)
        if "error" in info:
            raise ValueError(info["error"])
        x, y, width, height = (int(info[key]) for key in ("x", "y", "width", "height"))
        size = width * height * 3
        if width <= 0 or height <= 0 or not 0 < size <= MAX_REPLY_BYTES or size != info["size"]:
            raise ValueError("Invalid PDF raster dimensions")
        pixels = self.process.stdout.read(size)
        if len(pixels) != size:
            raise OSError("Incomplete PDF raster data")
        return x, y, width, height, width * 3, pixels

    def cancel(self):
        self.cancelled = True
        if self.process is not None:
            try:
                self.process.kill()
            except OSError:
                pass

    def close(self):
        if self.process is not None:
            self.process.wait()
            for stream in (self.process.stdin, self.process.stdout):
                try:
                    stream.close()
                except OSError:
                    pass
        self.directory.cleanup()


class ReaderRaster(QObject):
    ready = pyqtSignal(object, object, object)
    _completed = pyqtSignal(object)

    def __init__(self, parent):
        super().__init__(parent)
        self.source = None
        self.color_mode = "rgb"
        self.session = None
        self.request = None
        self.future = None
        self.timeout = QTimer(self, singleShot=True, interval=20000)
        self.timeout.timeout.connect(self._timed_out)
        self._completed.connect(self._finish, Qt.QueuedConnection)

    def submit(self, document, token, page, zoom, clip):
        if self.request is not None:
            return False
        try:
            source = document, document.render_generation, self.color_mode
            if self.source != source:
                self.reset()
                self.session = _Session(document, self.color_mode)
                self.source = source
            self.request = token
            self.future = _executor.submit(self.session.render, page, zoom, clip)
        except (OSError, ValueError, RuntimeError) as error:
            self.reset()
            self.ready.emit(token, None, str(error))
            return True
        target = weakref.ref(self)
        session = self.session

        def completed(future):
            receiver = target()
            if receiver is not None:
                try:
                    receiver._completed.emit(future)
                    return
                except RuntimeError:
                    pass  # The Qt view was deleted while the worker was active.
            if not session.cancelled:
                session.cancel()
                session.close()

        self.future.add_done_callback(completed)
        self.timeout.start()
        return True

    def _finish(self, future):
        if future is not self.future:
            return
        token, self.request = self.request, None
        self.future = None
        self.timeout.stop()
        try:
            pixels = future.result()
        except (OSError, ValueError, KeyError, TypeError) as error:
            self.reset()
            self.ready.emit(token, None, str(error))
        else:
            self.ready.emit(token, pixels, None)

    def _timed_out(self):
        token = self.request
        self.reset()
        if token is not None:
            self.ready.emit(token, None, "PDF raster worker timed out")

    def reset(self):
        self.timeout.stop()
        self.request = None
        self.source = None
        session, self.session = self.session, None
        future, self.future = self.future, None
        if session is None:
            return
        session.cancel()
        if future is None or future.cancel() or future.done():
            _executor.submit(session.close)
        else:
            future.add_done_callback(lambda _future: session.close())
