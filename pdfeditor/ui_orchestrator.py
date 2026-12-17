"""One Qt event bridge per application. Widget calls stay on the Qt thread."""
import math
from time import monotonic
import weakref

from PyQt5 import sip
from PyQt5.QtCore import QCoreApplication, QObject, QTimer

from .ui_policy import Lane, UiPolicy


class UiOrchestrator(QObject):
    def __init__(self, app):
        super().__init__(app)
        self.policy = UiPolicy()
        self.timer = QTimer(self)
        self.timer.setSingleShot(True)
        self.timer.timeout.connect(self._dispatch)

    def interaction(self):
        self.policy.interaction(monotonic())

    def zoom(self):
        self.policy.zoom(monotonic())

    def cancel(self, callback, lane):
        self.policy.pending.pop((weakref.WeakMethod(callback), lane), None)

    def post(self, callback, lane):
        self.policy.post(weakref.WeakMethod(callback), lane, monotonic())
        if not self.timer.isActive() or (lane < Lane.SIDEBAR and self.timer.remainingTime() > 0):
            self.timer.start(0)

    def _dispatch(self):
        now = monotonic()
        task, wake = self.policy.take(now)
        if task is None:
            if wake is not None:
                self.timer.start(max(1, math.ceil((wake - now) * 1000)))
            return
        # One callback per event-loop turn lets queued input run between batches.
        if self.policy.pending:
            self.timer.start(0)
        callback = task[0]()
        if callback is not None and not sip.isdeleted(callback.__self__):
            callback()


def orchestrator():
    app = QCoreApplication.instance()
    bridge = getattr(app, "_leaflet_ui_orchestrator", None)
    if bridge is None:
        bridge = app._leaflet_ui_orchestrator = UiOrchestrator(app)
    return bridge
