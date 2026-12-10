"""Client for rendering PDF previews and visible tiles in a headless process."""
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import threading
import weakref

from PyQt5.QtCore import QObject, Qt, QTimer, pyqtSignal

from .dev_trace import worker_finish, worker_start
from .ocr_page_source import renderer_command
from .paths import is_frozen, resource

MAX_REPLY_BYTES = 16 * 1024 * 1024
MAX_CONCURRENT_WORKERS = 4
_executor = ThreadPoolExecutor(max_workers=8, thread_name_prefix="leaflet-pdf-raster")


def _line(value):
    return json.dumps(value).encode() + b"\n"


class _SharedSnapshot:
    def __init__(self, document, color_mode):
        self.directory = TemporaryDirectory(
            prefix="leaflet-reader-raster-", ignore_cleanup_errors=True)
        self.path = str(Path(self.directory.name) / "document.pdf")
        try:
            self.password = document.write_raster_snapshot(self.path)
        except Exception:
            self.directory.cleanup()
            raise
        self.color_mode = color_mode
        self._lock = threading.Lock()
        self._refs = 1
        self._released = False

    def acquire(self):
        with self._lock:
            if self._released:
                return False
            self._refs += 1
            return True

    def release(self):
        clean = False
        with self._lock:
            self._refs -= 1
            if self._refs <= 0 and not self._released:
                self._released = True
                clean = True
        if clean:
            self.directory.cleanup()


class _Session:
    def __init__(self, snapshot, slot=0):
        if not snapshot.acquire():
            raise OSError("PDF raster snapshot released")
        self.snapshot = snapshot
        self.slot = slot
        self.initial = dict(
            path=snapshot.path,
            password=snapshot.password,
            max_page_bytes=MAX_REPLY_BYTES,
            color_mode=snapshot.color_mode,
        )
        self.process = None
        self.cancelled = False

    def render(self, page, zoom, clip):
        if self.cancelled:
            raise OSError("PDF raster worker cancelled")
        token = worker_start(f"CPU Worker #{self.slot}", f"CPU 래스터 · p.{int(page) + 1}")
        try:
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
        finally:
            worker_finish(token)

    def cancel(self):
        self.cancelled = True
        if self.process is not None:
            try:
                self.process.kill()
            except OSError:
                pass

    def close(self):
        try:
            if self.process is not None:
                self.process.wait()
                for stream in (self.process.stdin, self.process.stdout):
                    try:
                        stream.close()
                    except OSError:
                        pass
        finally:
            snapshot, self.snapshot = self.snapshot, None
            if snapshot is not None:
                snapshot.release()


class ReaderRaster(QObject):
    ready = pyqtSignal(object, object, object)
    _completed = pyqtSignal(object)

    def __init__(self, parent, max_workers=MAX_CONCURRENT_WORKERS):
        super().__init__(parent)
        self._max_workers = max(1, min(MAX_CONCURRENT_WORKERS, int(max_workers)))
        self.source = None
        self.color_mode = "rgb"
        self._snapshot = None
        self._idle_sessions = []
        self._active = {}
        self.timeout = QTimer(self, singleShot=True, interval=20000)
        self.timeout.timeout.connect(self._timed_out)
        self._completed.connect(self._finish, Qt.QueuedConnection)

    @property
    def busy(self):
        return len(self._active) >= self._max_workers

    @property
    def request(self):
        if not self._active:
            return None
        return next(iter(self._active.values()))[0]

    def _next_slot(self):
        used = {session.slot for _, session in self._active.values()}
        used.update(session.slot for session in self._idle_sessions)
        slot = 0
        while slot in used:
            slot += 1
        return slot

    def submit(self, document, token, page, zoom, clip):
        if self.busy:
            return False
        session = None
        reused = False
        try:
            source = document, document.render_generation, self.color_mode
            if self.source != source:
                self.reset()
                self._snapshot = _SharedSnapshot(document, self.color_mode)
                self.source = source
            if self._idle_sessions:
                session = self._idle_sessions.pop(0)
                reused = True
            else:
                session = _Session(self._snapshot, self._next_slot())
            future = _executor.submit(session.render, page, zoom, clip)
            self._active[future] = (token, session)
        except (OSError, ValueError, RuntimeError) as error:
            if session is not None:
                session.cancel()
                if reused:
                    _executor.submit(session.close)
                else:
                    session.close()
            self.ready.emit(token, None, str(error))
            return True
        target = weakref.ref(self)

        def completed(done_future):
            receiver = target()
            if receiver is not None:
                try:
                    receiver._completed.emit(done_future)
                    return
                except RuntimeError:
                    pass  # The Qt view was deleted while the worker was active.
            if not session.cancelled:
                session.cancel()
                session.close()

        future.add_done_callback(completed)
        self.timeout.start()
        return True

    def _finish(self, future):
        entry = self._active.pop(future, None)
        if entry is None:
            return
        token, session = entry
        if self._active:
            self.timeout.start()
        else:
            self.timeout.stop()
        try:
            pixels = future.result()
        except (OSError, ValueError, KeyError, TypeError) as error:
            session.cancel()
            _executor.submit(session.close)
            self.ready.emit(token, None, str(error))
        else:
            if not session.cancelled and self._snapshot is session.snapshot:
                self._idle_sessions.append(session)
            else:
                session.cancel()
                _executor.submit(session.close)
            self.ready.emit(token, pixels, None)

    def _timed_out(self):
        tokens = [token for token, _ in self._active.values()]
        self.reset()
        for token in tokens:
            self.ready.emit(token, None, "PDF raster worker timed out")

    def reset(self):
        self.timeout.stop()
        self.source = None
        snapshot, self._snapshot = self._snapshot, None
        active = list(self._active.items())
        self._active.clear()
        idle = self._idle_sessions[:]
        self._idle_sessions.clear()
        for future, (_token, session) in active:
            session.cancel()
            if future.cancel() or future.done():
                _executor.submit(session.close)
            else:
                future.add_done_callback(lambda _future, s=session: s.close())
        for session in idle:
            session.cancel()
            _executor.submit(session.close)
        if snapshot is not None:
            snapshot.release()
