"""Out-of-process Qt 6 window controller. No GUI binding is imported by the host."""
from pathlib import Path
import os
import subprocess
import sys


class AppWindow:
    def __init__(self, path=None, *, updates_enabled=False, read_only=False):
        self.path = Path(path).resolve() if path else None
        self.updates_enabled = bool(updates_enabled)
        self.read_only = bool(read_only)
        self.process = None

    def show(self):
        if self.isVisible():
            return self
        root = Path(__file__).resolve().parents[1]
        exe = root / "native/bin/qt_shell/leaflet-qt.exe"
        args = [str(exe)]
        if not self.updates_enabled:
            args.append("--embedded")
        if self.read_only:
            args.append("--read-only")
        if self.path:
            args.append(str(self.path))
        env = os.environ.copy()
        env["LEAFLET_REPO_ROOT"] = str(root)
        env["LEAFLET_PYTHON_EXE"] = str(root / ".venv/Scripts/python.exe") if (root / ".venv/Scripts/python.exe").is_file() else sys.executable
        self.process = subprocess.Popen(args, env=env, cwd=root)
        return self

    def isVisible(self):
        return self.process is not None and self.process.poll() is None

    def close(self):
        """Request a normal close so that the editor can ask about unsaved work."""
        if not self.isVisible():
            return
        import ctypes
        from ctypes import wintypes
        user = ctypes.WinDLL("user32", use_last_error=True)
        callback = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

        @callback
        def visit(hwnd, _):
            pid = wintypes.DWORD()
            handle = wintypes.HWND(hwnd)
            user.GetWindowThreadProcessId(handle, ctypes.byref(pid))
            if pid.value == self.process.pid and user.IsWindowVisible(handle) and user.IsWindowEnabled(handle):
                user.PostMessageW(handle, 0x0010, 0, 0)
            return True

        user.EnumWindows(visit, 0)

    def new_window(self, path=None):
        return AppWindow(path, updates_enabled=self.updates_enabled, read_only=self.read_only).show()


def new_window(path=None, *, updates_enabled=False, read_only=False):
    return AppWindow(path, updates_enabled=updates_enabled, read_only=read_only).show()
