"""UI work ordering. This module deliberately has no toolkit dependencies."""
from enum import IntEnum


class Lane(IntEnum):
    DISPLAY = 1
    SHARP = 2
    SIDEBAR = 3
    ORGANIZER = 4
    PREFETCH = 5


class UiPolicy:
    """Queue refresh requests only. Running page jobs belong to the renderer."""
    def __init__(self):
        self.pending = {}
        self.busy_until = 0.0

        self.zoom_until = 0.0

    def zoom(self, now):
        self.interaction(now)
        self.zoom_until = now + .09

    def interaction(self, now):
        self.busy_until = now + .09

    def post(self, owner, lane, now):
        # Preserve the oldest deadline when multiple signals request the same refresh.
        self.pending.setdefault((owner, lane), now)

    def take(self, now):
        chosen = None
        wake = None
        rank = None
        for key, since in self.pending.items():
            lane = key[1]
            if lane >= Lane.SIDEBAR:
                due = max(self.zoom_until, min(self.busy_until, since + .25))
                if due > now:
                    wake = due if wake is None else min(wake, due)
                    continue
            priority = (0 if now - since >= .25 and lane != Lane.PREFETCH else lane, since)
            if rank is None or priority < rank:
                chosen, rank = key, priority
        if chosen is not None:
            self.pending.pop(chosen)
            return chosen, None
        return None, wake
