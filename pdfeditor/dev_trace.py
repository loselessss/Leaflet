"""Bounded process-wide event buffer for the development inspector."""
from ctypes import CDLL, POINTER, c_int, c_size_t, c_uint64
from pathlib import Path
from threading import Lock
from time import perf_counter_ns
from weakref import WeakKeyDictionary

_lock = Lock()
_events = []
_sharp = WeakKeyDictionary()
_epoch = 0
_active = False
_gpu = None
_gpu_checked = False


def gpu_library():
    global _gpu, _gpu_checked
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
    global _active, _epoch
    with _lock:
        if _active == enabled:
            return
        _epoch += 1
        _active = enabled
        _sharp.clear()
        if enabled:
            _events.clear()
    library = gpu_library()
    if library is not None:
        library.leaflet_dx12_trace_enable(int(enabled))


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
            _events.append(("IPC", name, start, end, None))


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
        _events.append(("Sharp", f"선명화 · {outcome}", request[1], end, None))


def sharp_finish(surface, outcome):
    if _active:
        with _lock:
            _finish_sharp(surface, outcome, perf_counter_ns())


def sharp_pending():
    with _lock:
        now = perf_counter_ns()
        return [("Sharp", "선명화 · 진행 중", start, now, None)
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
                           start, end, None))
    return events
