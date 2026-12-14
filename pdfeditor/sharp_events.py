"""Deliver native tile publication and completion on the Qt UI thread."""
import sys

from PyQt5.QtCore import QObject, QTimer

if sys.platform == "win32":
    import ctypes
    from PyQt5.QtCore import QWinEventNotifier

    _close = ctypes.WinDLL("kernel32").CloseHandle
    _close.argtypes = (ctypes.c_void_p,)


class SharpEvents(QObject):
    def __init__(self, view):
        super().__init__(view)
        self._source = None

    def isActive(self):
        return self._source is not None

    def start(self):
        self.stop()
        surface = self.parent()._d2d_surface
        duplicate = getattr(surface, "take_sharp_event", None)
        handle = duplicate() if duplicate and sys.platform == "win32" else None
        if isinstance(handle, int) and handle:
            # Auto-reset retains a wake even if the job finished before start().
            try:
                source = QWinEventNotifier(handle, self)
            except Exception:
                _close(handle)
                raise
            source.destroyed.connect(lambda: _close(handle))
            source.activated.connect(self._wake)
        else:
            # Compatibility with older renderer DLLs without the event export.
            source = QTimer(self)
            source.timeout.connect(self._wake)
            source.start(16)
        self._source = source

    def _wake(self, *args):
        if self._source is not None and self.sender() is self._source:
            self.parent()._on_sharp_event()

    def stop(self):
        source, self._source = self._source, None
        if source is not None:
            if isinstance(source, QTimer):
                source.stop()
            else:
                source.setEnabled(False)
            source.deleteLater()
