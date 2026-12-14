"""Client for rendering PDF previews and visible tiles in a headless process."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from tempfile import TemporaryDirectory
import shutil
import threading
import weakref

from PyQt5.QtCore import QObject, Qt, QTimer, pyqtSignal

from .raster_pool import pool, LIMIT, worker_limit
from .sidebar_thumbnail_worker import THUMBNAIL_WORKERS, _executor as _thumbnail_executor, cached_thumbnail

MAX_REPLY_BYTES = 16 * 1024 * 1024
MAX_CONCURRENT_WORKERS = LIMIT
_executor = ThreadPoolExecutor(max_workers=8, thread_name_prefix="leaflet-pdf-raster")


class _SharedSnapshot:
    def __init__(self, document, color_mode, role):
        self.directory = TemporaryDirectory(
            prefix="leaflet-reader-raster-", ignore_cleanup_errors=True)
        self.path = str(Path(self.directory.name) / "document.pdf")
        try:
            self.role = role
            self.identity = None
            self.owner = object()
            original = document.immutable_snapshot_path() if role != "reader" else None
            if original:
                if not document.link_immutable_snapshot(self.path):
                    shutil.copyfile(original, self.path)
                self.password = None
                revision = getattr(document, "_source_revision", None)
                cache_enabled = getattr(document, "thumbnail_disk_cache", document.disk_render_cache)
                if revision and cache_enabled and color_mode == "rgb":
                    self.identity = (document.path, tuple(revision))
            else:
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
            pool.release(self.owner)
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
        self._cancel = threading.Event()

    @property
    def cancelled(self):
        return self._cancel.is_set()

    def render(self, page, zoom, clip):
        snapshot = self.snapshot
        request = dict(page=page, zoom=zoom, display_list=snapshot.role == "reader")
        if clip is not None:
            request["clip"] = clip

        def render_page():
            info, pixels = pool.render(snapshot.owner, snapshot.role, self.initial,
                                       request, self._cancel)
            if self.cancelled:
                raise OSError("Raster request cancelled")
            w, h = info["width"], info["height"]
            return info["x"], info["y"], w, h, w * 3, pixels

        if snapshot.identity and clip is None:
            return (0, 0, *cached_thumbnail(snapshot.identity, page, zoom,
                                            lambda: render_page()[2:], snapshot.role))
        return render_page()

    def cancel(self):
        self._cancel.set()

    def close(self):
        snapshot, self.snapshot = self.snapshot, None
        if snapshot is not None:
            snapshot.release()


class ReaderRaster(QObject):
    ready = pyqtSignal(object, object, object)
    _completed = pyqtSignal(object)

    def __init__(self, parent, max_workers=None, *, role="reader"):
        super().__init__(parent)
        self.role = role
        self._max_workers = max(1, min(MAX_CONCURRENT_WORKERS, worker_limit() if max_workers is None else int(max_workers)))
        if role in ("thumbnail", "organizer"):
            self._max_workers = min(self._max_workers, THUMBNAIL_WORKERS, worker_limit())
        self.source = None
        self.color_mode = "rgb"
        self._snapshot = None
        self._idle_sessions = []
        self._active = {}
        self.timeout = QTimer(self, singleShot=True, interval=20000)
        self.timeout.timeout.connect(self._timed_out)
        self._completed.connect(self._finish, Qt.QueuedConnection)

    @property
    def capacity(self):
        return self._max_workers

    @property
    def busy(self):
        return len(self._active) >= self._max_workers

    @property
    def request(self):
        if not self._active:
            return None
        return next(iter(self._active.values()))[0]

    def pending(self, token):
        return any(current == token for current, _ in self._active.values())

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
                self._snapshot = _SharedSnapshot(document, self.color_mode, self.role)
                self.source = source
            if self._idle_sessions:
                session = self._idle_sessions.pop(0)
                reused = True
            else:
                session = _Session(self._snapshot, self._next_slot())
            executor = _executor if self.role == "reader" else _thumbnail_executor
            future = executor.submit(session.render, page, zoom, clip)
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
