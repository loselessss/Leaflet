"""Dispatch application-wide Qt events once, including in multi-window hosts."""
from weakref import WeakSet

from PyQt5.QtCore import QEvent, QObject, pyqtSignal
from PyQt5.QtWidgets import QWidget


class ApplicationEvents(QObject):
    window_shown = pyqtSignal(object)
    input_events = frozenset((QEvent.KeyPress, QEvent.DragEnter, QEvent.DragMove, QEvent.Drop))
    translation_events = frozenset((QEvent.ChildAdded, QEvent.Polish, QEvent.Show))

    def __init__(self, app):
        super().__init__(app)
        self.windows = WeakSet()
        self.translator = None

    def eventFilter(self, watched, event):
        kind = event.type()
        if kind in self.translation_events:
            if self.translator is not None:
                self.translator.handle_event(watched, kind)
            if kind == QEvent.Show and isinstance(watched, QWidget) and watched.isWindow():
                self.window_shown.emit(watched)
        elif kind in self.input_events and isinstance(watched, QWidget):
            owner = watched
            while owner is not None:
                if owner in self.windows:
                    if kind == QEvent.KeyPress:
                        return owner._handle_presentation_key(event)
                    return owner._handle_document_drop(watched, event)
                owner = owner.parentWidget()
        return False


def application_events(app):
    dispatcher = getattr(app, "_leaflet_application_events", None)
    if dispatcher is None:
        dispatcher = app._leaflet_application_events = ApplicationEvents(app)
        app.installEventFilter(dispatcher)
    return dispatcher
