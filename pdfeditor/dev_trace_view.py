"""Module, call tree and time-ordered views for development profiling."""
from bisect import bisect_right
from collections import defaultdict
from dataclasses import dataclass
from PyQt5.QtCore import Qt
from PyQt5.QtGui import QColor
from PyQt5.QtWidgets import QApplication, QStyledItemDelegate, QTreeWidget, QTreeWidgetItem


@dataclass
class Call:
    module: str
    path: tuple
    start: int
    end: int
    cpu: int
    own_cpu: int
    own_wall: int


def attach_rust(calls, native):
    """Charge measured Rust code once, underneath its Python FFI boundary."""
    boundaries = sorted((call for call in calls if call.path[-1].startswith("PyO3 ")),
                        key=lambda call: call.start)
    starts = [call.start for call in boundaries]
    parents = []
    for name, start, end, cpu in sorted(native, key=lambda row: (row[1], -row[2])):
        index = bisect_right(starts, start) - 1
        while index >= 0 and boundaries[index].end < end:
            index -= 1
        if index < 0:
            continue
        boundary = boundaries[index]
        while parents and not (parents[-1].start <= start and end <= parents[-1].end):
            parents.pop()
        parent = parents[-1] if parents else boundary
        wall = end - start
        own_cpu = min(cpu, parent.own_cpu)
        own_wall = min(wall, parent.own_wall)
        parent.own_cpu -= own_cpu
        parent.own_wall -= own_wall
        node = Call(boundary.module, parent.path + ("Rust " + name,),
                    start, end, cpu, own_cpu, own_wall)
        calls.append(node)
        parents.append(node)


def summarize(calls):
    totals = defaultdict(lambda: [0, 0, 0])
    for call in calls:
        row = totals[call.module, call.path]
        row[0] += 1
        row[1] += call.own_cpu
        row[2] += call.own_wall
    return totals


def timeline_events(calls, other):
    events = [(*event, None) for event in other]
    for call in calls:
        name = call.path[-1]
        lane = ("FFI" if name.startswith("PyO3 ") else
                "Rust CPU" if name.startswith("Rust ") else "Python CPU")
        events.append((lane, name, call.start, call.end, call.own_cpu, call.own_wall))
    return sorted(events, key=lambda event: event[2])


class TimeBar(QStyledItemDelegate):
    colors = {"Sharp": "#9f4766", "GPU": "#7364db", "IPC": "#ba731d", "FFI": "#2f8e88",
              "Rust CPU": "#387bbc", "Python CPU": "#65758a"}

    def paint(self, painter, option, index):
        super().paint(painter, option, index)
        span = index.data(Qt.UserRole)
        if span is None:
            return
        start, end, lane = span
        area = option.rect.adjusted(4, 3, -4, -3)
        if area.width() > 0 and area.height() > 0:
            left = min(area.width() - 1, int(start * area.width()))
            width = max(1, int(end * area.width()) - left)
            painter.fillRect(area.x() + left, area.y(), width, area.height(),
                             QColor(self.colors[lane]))


class TraceItem(QTreeWidgetItem):
    sort_value = Qt.UserRole + 1

    def __lt__(self, other):
        column = self.treeWidget().sortColumn()
        if column <= 0:
            return super().__lt__(other)
        left = self.data(column, self.sort_value)
        right = other.data(column, self.sort_value)
        if left is None or right is None:
            if left is right:
                return super().__lt__(other)
            ascending = self.treeWidget().header().sortIndicatorOrder() == Qt.AscendingOrder
            return (right is None) == ascending
        return left < right


class TraceTree(QTreeWidget):
    module_headers = ("Module / call", "Calls", "Self CPU (ms)", "Self wall / wait (ms)")
    timeline_headers = ("Lane", "Event", "Start (ms)", "Wall / GPU (ms)",
                        "Self CPU (ms)", "Self wall (ms)", "Relative time")

    def __init__(self, parent, headers, order):
        super().__init__(parent)
        self.setHeaderLabels(headers)
        self.setSortingEnabled(True)
        self.sortByColumn(2, order)

    def copy_rows(self):
        rows = ["\t".join(self.headerItem().text(i) for i in range(self.columnCount()))]
        def add(parent, depth):
            for index in range(parent.childCount()):
                item = parent.child(index)
                rows.append("  " * depth + "\t".join(item.text(i) for i in range(self.columnCount())))
                add(item, depth + 1)
        add(self.invisibleRootItem(), 0)
        QApplication.clipboard().setText("\n".join(rows))

    def show_modules(self, totals):
        expanded = set()
        def remember(parent, path=()):
            for index in range(parent.childCount()):
                item = parent.child(index)
                key = path + (item.text(0),)
                if item.isExpanded():
                    expanded.add(key)
                remember(item, key)
        remember(self.invisibleRootItem())
        self.clear()
        modules = defaultdict(lambda: [0, 0, 0])
        for (module, _), data in totals.items():
            row = modules[module]
            for column, value in enumerate(data):
                row[column] += value
        nodes = {}

        def add(path, parent, data):
            count, cpu, wall = data
            item = TraceItem(parent, [path[-1], str(count), f"{cpu / 1e6:.3f}", f"{wall / 1e6:.3f}"])
            for column, value in enumerate(data, start=1):
                item.setData(column, TraceItem.sort_value, value)
            nodes[path] = item
            item.setExpanded(path in expanded)

        for module, data in modules.items():
            add((module,), self, data)
        for (module, path), data in sorted(totals.items(), key=lambda entry: len(entry[0][1])):
            full = (module,) + path
            for depth in range(2, len(full)):
                key = full[:depth]
                if key not in nodes:
                    add(key, nodes[key[:-1]], (0, 0, 0))
            add(full, nodes[full[:-1]], data)

    def show_events(self, events, origin):
        self.clear()
        if self.itemDelegateForColumn(6) is None:
            self.setItemDelegateForColumn(6, TimeBar(self))
            self.setColumnWidth(6, 130)
        if not events:
            return
        left = events[0][2]
        width = max(1, max(event[3] for event in events) - left)
        for lane, name, start, end, cpu, own_wall in events:
            item = TraceItem(self, [lane, name, f"{(start - origin) / 1e6:.3f}",
                                        f"{(end - start) / 1e6:.3f}",
                                        "" if cpu is None else f"{cpu / 1e6:.3f}",
                                        "" if own_wall is None else f"{own_wall / 1e6:.3f}"])
            for column, value in enumerate((name, start, end - start, cpu, own_wall, start), start=1):
                item.setData(column, TraceItem.sort_value, value)
            item.setData(6, Qt.UserRole, ((start - left) / width, (end - left) / width, lane))
