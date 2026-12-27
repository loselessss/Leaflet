"""Reader jobs backed by one persistent Rust renderer service."""
import atexit
from contextlib import contextmanager
from contextvars import ContextVar
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import threading
import time
import uuid

from .dev_trace import (
    is_active,
    record_worker_span,
    worker_discard,
    worker_finish,
    worker_start,
)

# The Rust launcher builds its command between snapshot export and submission.
# Scope the alias to that one launch, including nested launches and exceptions.
_launch = ContextVar("scene_launch", default=None)


@contextmanager
def scene_launch():
    token = _launch.set({})
    try:
        yield
    finally:
        _launch.reset(token)


def reuse_snapshot(document, destination):
    launch = _launch.get()
    if (launch is None or os.environ.get("MUPDF_MT") == "0"
            or os.environ.get("LEAFLET_SCENE_SERVICE") == "0"
            or not document.immutable_snapshot_path()):
        return False
    from .paths import gpu_scene_worker_command
    if "--bridge" not in gpu_scene_worker_command(disk_cache=False):
        return False
    launch[destination] = document._snapshot
    return True


_services = {}
_services_lock = threading.Lock()


class SceneServiceJob:
    def __init__(self, service, identifier, command, cleanup_directory):
        self.snapshot = None
        self.service = service
        self.identifier = identifier
        self.args = command
        self.cleanup_directory = cleanup_directory
        self.returncode = None
        self.cancelled_at = None
        self.hard_cancel_at = None
        self.finished = threading.Event()
        self.trace_request = None
        self.worker_slot = None
        self.page_num = None
        self.background = False

    def poll(self):
        self.service.collect(self)
        return self.returncode

    def wait(self, timeout=None):
        if not self.finished.wait(timeout):
            raise subprocess.TimeoutExpired(self.args, timeout)
        return self.returncode

    def promote(self):
        with self.service.lock:
            if self.returncode is None:
                (self.service.directory / (self.identifier + ".foreground")).touch()

    def terminate(self):
        with self.service.lock:
            if self.returncode is None:
                if self.cancelled_at is None:
                    self.cancelled_at = time.monotonic()
                (self.service.directory / (self.identifier + ".cancel")).touch()

    def kill(self):
        self.terminate()
        # Let other pages finish while cancellation drains submitted objects.
        # A stalled native call eventually restarts the isolated service.
        with self.service.lock:
            if self.hard_cancel_at is None:
                self.hard_cancel_at = time.monotonic() + 2

    def memory_bytes(self):
        from .render_memory import process_memory_bytes
        with self.service.lock:
            count = max(1, len(self.service.jobs))
        return process_memory_bytes(self.service.process) // count


class SceneService:
    def __init__(self, executable, cwd=None, env=None):
        self.directory = Path(tempfile.mkdtemp(prefix="leaflet-scene-service-"))
        self.lock = threading.RLock()
        self.jobs = {}
        self._used_slots = set()
        self.idle_since = time.monotonic()
        self.set_trace_enabled(is_active())
        try:
            self.process = subprocess.Popen(
                [executable, "--service", str(self.directory), str(os.getpid())],
                cwd=cwd, env=env, stdin=subprocess.DEVNULL,
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        except Exception:
            shutil.rmtree(self.directory, ignore_errors=True)
            raise
        threading.Thread(target=self._monitor, daemon=True,
                         name="scene-service-results").start()

    def submit(self, command, cleanup_directory=None):
        if any("\0" in word for word in command):
            raise ValueError("Invalid native scene argument")
        background = "--background" in command
        identifier = ("1-" if background else "0-") + uuid.uuid4().hex
        job = SceneServiceJob(self, identifier, command, cleanup_directory)
        slot = 0
        with self.lock:
            if self.process.poll() is not None:
                raise OSError("Native scene service exited")
            while slot in self._used_slots:
                slot += 1
            self._used_slots.add(slot)
            job.worker_slot = slot
            job.background = background
            self.jobs[identifier] = job
            self.idle_since = time.monotonic()
            path = self.directory / (identifier + ".req")
            temporary = path.with_suffix(".tmp")
            label = "프리페치 컴파일" if background else "장면 컴파일"
            try:
                idx = command.index("--page")
                page_num = int(command[idx + 1]) + 1
                job.page_num = page_num
                label = f"{label} · p.{page_num}"
            except (ValueError, IndexError):
                pass
            try:
                launch = _launch.get()
                if launch:
                    for i, argument in enumerate(command):
                        snapshot = launch.get(argument)
                        if snapshot is not None:
                            snapshot.acquire_reader()
                            job.snapshot = snapshot
                            command = list(command)
                            command[i] = snapshot.path
                            break
                temporary.write_text("\0".join(command[1:]), encoding="utf-8")
                job.trace_request = worker_start(f"CPU Worker #{slot}", label)
                temporary.replace(path)
            except Exception:
                if job.snapshot is not None:
                    job.snapshot.release_reader()
                worker_finish(job.trace_request, "실패")
                self._used_slots.discard(slot)
                self.jobs.pop(identifier)
                temporary.unlink(missing_ok=True)
                raise
        return job

    def set_trace_enabled(self, enabled):
        flag = self.directory / "trace.on"
        try:
            if enabled:
                flag.touch()
            else:
                flag.unlink(missing_ok=True)
        except OSError:
            pass

    def _record_lane_traces(self, job):
        lanes_path = self.directory / (job.identifier + ".lanes")
        if not lanes_path.is_file():
            return False
        try:
            text = lanes_path.read_text(encoding="utf-8")
        except OSError:
            return False
        spans = []
        for raw in text.splitlines():
            parts = raw.split("\t")
            if len(parts) != 4:
                continue
            try:
                lane = int(parts[0])
                kind = parts[1]
                start_ns = int(parts[2])
                end_ns = int(parts[3])
            except ValueError:
                continue
            if end_ns > start_ns:
                spans.append((lane, kind, start_ns, end_ns))
        if not spans:
            return False
        worker_discard(job.trace_request)
        for lane, kind, start_ns, end_ns in spans:
            kind_label = "장면 준비" if kind == "M" else "경로 경계"
            label = (
                f"{kind_label} · p.{job.page_num}"
                if job.page_num is not None else kind_label
            )
            module = f"GPU Scene Worker #{lane}" if lane >= 0 else "GPU Scene Worker"
            record_worker_span(module, label, start_ns, end_ns)
        return True

    def _complete(self, job, code):
        if code == 0 and job.cancelled_at is None and self._record_lane_traces(job):
            pass
        else:
            worker_finish(job.trace_request, "취소" if job.cancelled_at is not None else None)
        if job.worker_slot is not None:
            self._used_slots.discard(job.worker_slot)
        job.returncode = -15 if job.cancelled_at is not None and code == 0 else code
        self.jobs.pop(job.identifier, None)
        if job.snapshot is not None:
            job.snapshot.release_reader()
            job.snapshot = None
        if job.cancelled_at is not None and job.cleanup_directory:
            shutil.rmtree(job.cleanup_directory, ignore_errors=True)
        for suffix in (".done", ".cancel", ".foreground", ".req", ".tmp", ".lanes", ".lanes.tmp"):
            (self.directory / (job.identifier + suffix)).unlink(missing_ok=True)
        self.idle_since = time.monotonic()
        job.finished.set()

    def collect(self, job):
        with self.lock:
            if job.returncode is not None:
                return
            path = self.directory / (job.identifier + ".done")
            if path.is_file():
                try:
                    code = int(path.read_text(encoding="ascii"))
                except (OSError, ValueError):
                    return
                self._complete(job, code)
            elif self.process.poll() is not None:
                self._complete(job, self.process.returncode or 1)

    def _monitor(self):
        while True:
            stop = False
            with self.lock:
                exited = self.process.poll()
                for job in tuple(self.jobs.values()):
                    self.collect(job)
                    if (job.returncode is None and job.hard_cancel_at is not None and
                            time.monotonic() >= job.hard_cancel_at):
                        stop = True
                if not self.jobs and time.monotonic() - self.idle_since >= 30:
                    self.close()
                    exited = self.process.returncode
            if exited is not None:
                shutil.rmtree(self.directory, ignore_errors=True)
                return
            if stop:
                self.close()
            time.sleep(0.005 if self.jobs else 0.05)

    def close(self):
        with self.lock:
            if self.process.poll() is None:
                self.process.terminate()
                try:
                    self.process.wait(timeout=1)
                except subprocess.TimeoutExpired:
                    self.process.kill()
                    self.process.wait(timeout=1)
            for job in tuple(self.jobs.values()):
                self._complete(job, self.process.returncode or 1)
        shutil.rmtree(self.directory, ignore_errors=True)


def start_scene_job(command, *, cwd=None, env=None, cleanup_directory=None):
    executable = os.path.abspath(command[0])
    with _services_lock:
        service = _services.get(executable)
        if service is None or service.process.poll() is not None:
            service = SceneService(executable, cwd, env)
            _services[executable] = service
        try:
            return service.submit(command, cleanup_directory)
        except OSError:
            if service.process.poll() is None:
                raise
            service = SceneService(executable, cwd, env)
            _services[executable] = service
            return service.submit(command, cleanup_directory)


def set_trace_enabled(enabled):
    with _services_lock:
        for service in _services.values():
            service.set_trace_enabled(enabled)


def close_scene_services():
    with _services_lock:
        for service in _services.values():
            service.close()
        _services.clear()


atexit.register(close_scene_services)
