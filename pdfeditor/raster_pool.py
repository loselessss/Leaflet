"""Process-wide scheduler for isolated CPU PDF raster work."""
import atexit
import json
import os
import subprocess
import threading
from contextlib import contextmanager

from .dev_trace import worker_finish, worker_start
from .paths import resource
from .raster_command import renderer_command

LIMIT = 8


def worker_limit():
    from .settings import render_worker_limit
    return max(1, min(LIMIT, render_worker_limit() or (os.cpu_count() or 1) // 2))

_LABELS = {"reader": "CPU 래스터", "thumbnail": "사이드바 썸네일",
           "organizer": "페이지 정리 썸네일", "ocr": "OCR 입력 이미지"}


class _Slot:
    def __init__(self, index):
        self.index = index
        self.process = self.owner = self.role = None

    def stop(self):
        proc, self.process = self.process, None
        self.owner = None
        if proc is not None:
            if proc.poll() is None:
                proc.kill()
            proc.wait()
            proc.stdin.close()
            proc.stdout.close()

    def send(self, request):
        proc = self.process
        proc.stdin.write(json.dumps(request).encode() + b"\n")
        proc.stdin.flush()
        line = proc.stdout.readline(4096)
        if not line.endswith(b"\n"):
            raise OSError("Missing PDF raster response")
        info = json.loads(line)
        if "error" in info:
            raise ValueError(info["error"])
        return info

    def render(self, owner, job, request, cancelled):
        if self.process is None or self.process.poll() is not None:
            self.stop()
            self.process = subprocess.Popen(
                renderer_command("pool", self.index), stdin=subprocess.PIPE,
                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, close_fds=True,
                cwd=resource(), env=dict(os.environ, PYINSTALLER_RESET_ENVIRONMENT="1"),
                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        if cancelled and cancelled.is_set():
            raise OSError("Raster request cancelled")
        if self.owner is not owner:
            request = dict(request, job=job)
            self.owner = owner
        info = self.send(request)
        width, height = info["width"], info["height"]
        size = width * height * 3
        if min(width, height) <= 0 or size != info["size"] or size > job["max_page_bytes"]:
            raise ValueError("Invalid PDF raster dimensions")
        data = self.process.stdout.read(size)
        if len(data) != size:
            raise OSError("Truncated raster response")
        return info, data


class RasterPool:
    def __init__(self):
        self.slots = [_Slot(n) for n in range(LIMIT)]
        self.free = self.slots.copy()
        self.condition = threading.Condition()
        self.waiters = []

    @contextmanager
    def lease(self, owner, role, cancelled):
        # Reader interaction takes priority over queued background thumbnails.
        background = role in ("thumbnail", "organizer")
        entry = (background, object())
        ceiling = worker_limit()
        with self.condition:
            self.waiters.append(entry)
            try:
                while True:
                    if cancelled and cancelled.is_set():
                        raise OSError("Raster request cancelled")
                    available = [s for s in self.free if s.index < ceiling]
                    if available and min(self.waiters, key=lambda item: item[0]) is entry:
                        slot = min(available, key=lambda s: (s.owner is not owner, s.process is None))
                        break
                    self.condition.wait(.1)
                self.free.remove(slot)
                slot.role = role
            finally:
                self.waiters.remove(entry)
                self.condition.notify_all()
        try:
            yield slot
        finally:
            with self.condition:
                slot.role = None
                self.free.append(slot)
                self.condition.notify_all()

    def render(self, owner, role, job, request, cancelled=None):
        with self.lease(owner, role, cancelled) as slot:
            label = _LABELS[role] + f" · p.{request['page'] + 1}"
            token = worker_start(f"CPU Worker #{slot.index}", label)
            expired = threading.Event()

            def timeout():
                expired.set()
                proc = slot.process
                if proc is not None and proc.poll() is None:
                    proc.kill()

            timer = threading.Timer(60 if role == "ocr" else 20, timeout)
            timer.daemon = True
            timer.start()
            try:
                return slot.render(owner, job, request, cancelled)
            except Exception as exc:
                slot.stop()
                if expired.is_set():
                    raise TimeoutError("Raster worker timed out") from exc
                raise
            finally:
                timer.cancel()
                timer.join()
                worker_finish(token)

    def release(self, owner):
        # Called only after this owner's last outstanding request has returned.
        for slot in self.slots:
            with self.condition:
                if slot not in self.free or slot.owner is not owner:
                    continue
                self.free.remove(slot)
            try:
                slot.send({"release": True})
                slot.owner = None
            except (OSError, ValueError):
                slot.stop()
            finally:
                with self.condition:
                    self.free.append(slot)
                    self.condition.notify_all()

    def describe(self, pid, parent_pid=None):
        with self.condition:
            for slot in self.slots:
                proc = slot.process
                if proc is not None and proc.pid in (pid, parent_pid):
                    return f"CPU Worker #{slot.index} · " + _LABELS.get(slot.role, "대기")
        return None

    def shutdown(self):
        for slot in self.slots:
            slot.stop()


pool = RasterPool()
atexit.register(pool.shutdown)
