"""Serialize private pipe traffic outside the Qt event loop."""
import atexit
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import subprocess
import sys
import time

_executor = ThreadPoolExecutor(max_workers=1, thread_name_prefix="session-ipc")
_child = None
_pending = {}


def _stop():
    global _child
    child, _child = _child, None
    if child is not None:
        try:
            child.stdin.close()
        except OSError:
            pass
        try:
            child.wait(timeout=2)
        except subprocess.TimeoutExpired:
            child.kill()
            child.wait()
        child.stdout.close()


atexit.register(_stop)


def _send(kind, args, data=b""):
    global _child
    for attempt in range(2):
        try:
            if _child is None or _child.poll() is not None:
                _stop()
                frozen = getattr(sys, "frozen", False)
                cmd = [sys.executable] + (["--session-worker"] if frozen else ["-m", "pdfeditor.session_worker"])
                _child = subprocess.Popen(
                    cmd, cwd=None if frozen else Path(__file__).resolve().parents[1],
                    stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                    creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
            header = json.dumps([kind, args, len(data)]).encode() + b"\n"
            _child.stdin.write(header)
            if data:
                _child.stdin.write(data)
            _child.stdin.flush()
            pid, error, result = json.loads(_child.stdout.readline())
            break
        except (OSError, ValueError):
            _stop()
            if attempt:
                raise
    if error:
        raise OSError(error)
    return pid if kind == "position" else result


def save_position(database, path, state):
    key = database, path
    previous = _pending.get(key)
    if previous and previous[0] == state and not previous[1].done():
        return previous[1]
    future = _executor.submit(_send, "position", (database, path, state, time.time_ns()))
    _pending[key] = state, future
    if len(_pending) > 100:
        _pending.pop(next(iter(_pending)))
    return future


def pending_position(database, path):
    item = _pending.get((database, path))
    return item[0].copy() if item and not item[1].done() else None


def handoff(folder, item, data):
    # Installer launch is permitted only after the encrypted file is committed.
    return _executor.submit(_send, "handoff", (str(folder), item), data).result()


def flush(timeout=5):
    """Wait until queued position writes have finished and closed SQLite."""
    _executor.submit(lambda: None).result(timeout=timeout)
