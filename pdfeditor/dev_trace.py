"""Bounded process-wide event buffer for the development inspector."""
from ctypes import CDLL, POINTER, c_int, c_size_t, c_uint64
import os
from pathlib import Path
from threading import Lock
from time import perf_counter_ns
from weakref import WeakKeyDictionary

_lock = Lock()
_events = []
_sharp = WeakKeyDictionary()
_workers = {}
_next_worker_id = 0
_epoch = 0
_active = False
_gpu = None
_gpu_checked = False


def gpu_library():
    global _gpu, _gpu_checked
    if os.environ.get("LEAFLET_DX12_TILES") == "0":
        return None
    if not _gpu_checked:
        _gpu_checked = True
        dll = Path(__file__).resolve().parents[1] / "native/bin/leaflet_dx12_experiment.dll"
        try:
            library = CDLL(str(dll), winmode=0x1100)
            library.leaflet_dx12_trace_enable.argtypes = [c_int]
            library.leaflet_dx12_trace_enable.restype = None
            library.leaflet_dx12_trace_drain.argtypes = [POINTER(c_uint64 * 3), c_size_t]
            library.leaflet_dx12_trace_drain.restype = c_size_t
            _gpu = library
        except (OSError, AttributeError):
            pass
    return _gpu


def set_capture(enabled):
    global _active, _epoch, _next_worker_id
    with _lock:
        if _active == enabled:
            return
        _epoch += 1
        _active = enabled
        _sharp.clear()
        _workers.clear()
        _next_worker_id = 0
        if enabled:
            _events.clear()
    library = gpu_library()
    if library is not None:
        library.leaflet_dx12_trace_enable(int(enabled))
    try:
        from . import _path_packer
        setter = getattr(_path_packer, "gpu_set_trace_enabled", None)
        if setter is not None:
            setter(bool(enabled))
    except ImportError:
        pass
    try:
        from . import native_scene_service
        native_scene_service.set_trace_enabled(bool(enabled))
    except ImportError:
        pass


def is_active():
    return _active


def ipc_start():
    if _active:
        return _epoch, perf_counter_ns()
    return None


def ipc_finish(token, name):
    if token is None:
        return
    epoch, start = token
    end = perf_counter_ns()
    with _lock:
        if _active and epoch == _epoch and len(_events) < 4096:
            _events.append(("IPC", name, start, end, "CPU Worker #0"))


def worker_start(module, label):
    global _next_worker_id
    if not _active:
        return None
    now = perf_counter_ns()
    with _lock:
        if not _active:
            return None
        _next_worker_id += 1
        token_id = _next_worker_id
        _workers[token_id] = (module, label, now)
        return _epoch, token_id


def worker_finish(token, outcome=None):
    if token is None:
        return
    epoch, token_id = token
    end = perf_counter_ns()
    with _lock:
        entry = _workers.pop(token_id, None)
        if entry is None or not _active or epoch != _epoch:
            return
        module, label, start = entry
        lane = "CPU Worker" if module.startswith("CPU Worker") else module
        full_label = f"{label} · {outcome}" if outcome else label
        if len(_events) < 4096:
            _events.append((lane, full_label, start, end, module))


def worker_discard(token):
    if token is None:
        return
    _, token_id = token
    with _lock:
        _workers.pop(token_id, None)


def record_worker_span(module, label, start_ns, end_ns):
    start_ns = int(start_ns)
    end_ns = int(end_ns)
    if end_ns <= start_ns:
        return
    with _lock:
        if not _active or len(_events) >= 4096:
            return
        lane = "CPU Worker" if module.startswith("CPU Worker") else module
        _events.append((lane, label, start_ns, end_ns, module))


def worker_pending():
    with _lock:
        now = perf_counter_ns()
        return [
            ("CPU Worker" if module.startswith("CPU Worker") else module,
             f"{label} · 진행 중", start, now, module)
            for module, label, start in _workers.values()
        ]


def sharp_start():
    return perf_counter_ns() if _active else None


def sharp_requested(surface, key, started):
    with _lock:
        if not _active:
            return
        previous = _sharp.get(surface)
        if previous is not None and previous[0] == key:
            return
        _finish_sharp(surface, "교체됨", started)
        _sharp[surface] = key, started


def _finish_sharp(surface, outcome, end):
    request = _sharp.pop(surface, None)
    if request is not None and len(_events) < 4096:
        _events.append(("Sharp", f"선명화 · {outcome}", request[1], end, "GPU Worker"))


def sharp_finish(surface, outcome):
    if _active:
        with _lock:
            _finish_sharp(surface, outcome, perf_counter_ns())


def sharp_pending():
    with _lock:
        now = perf_counter_ns()
        return [("Sharp", "선명화 · 진행 중", start, now, "GPU Worker")
                for _, start in _sharp.values()]


def drain():
    with _lock:
        events = _events[:]
        _events.clear()
    if _gpu is not None:
        buffer = ((c_uint64 * 3) * 4096)()
        count = _gpu.leaflet_dx12_trace_drain(buffer, len(buffer))
        for kind, start, end in buffer[:count]:
            events.append(("GPU", ("DX12 tile binning", "DX12 tile draw")[kind],
                           start, end, "GPU Worker"))
    return events
