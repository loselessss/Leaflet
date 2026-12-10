"""Module, call tree and time-ordered views for development profiling."""
from bisect import bisect_right
from collections import defaultdict
from dataclasses import dataclass
from PyQt5.QtCore import Qt
from PyQt5.QtGui import QColor
from PyQt5.QtWidgets import QApplication, QHeaderView, QStyledItemDelegate, QTreeWidget, QTreeWidgetItem


def format_duration_ns(ns):
    if ns is None:
        return "—"
    if ns <= 0:
        return "0 µs"
    if ns < 1_000:
        return f"{int(round(ns))} ns"
    if ns < 100_000:
        return f"{ns / 1e3:.1f} µs"
    if ns < 1_000_000:
        return f"{ns / 1e3:.0f} µs"
    if ns < 100_000_000:
        return f"{ns / 1e6:.2f} ms"
    if ns < 1_000_000_000:
        return f"{ns / 1e6:.1f} ms"
    return f"{ns / 1e9:.2f} s"


def format_offset_ns(ns):
    if abs(ns) < 1_000_000_000:
        return f"{ns / 1e6:.1f} ms"
    return f"{ns / 1e9:.3f} s"


def format_count(count):
    return f"{int(count):,}"


def format_share(part, total):
    if total <= 0 or part <= 0:
        return "—"
    return f"{100.0 * part / total:.1f}%"


@dataclass
class Call:
    module: str
    path: tuple
    start: int
    end: int
    cpu: int
    own_cpu: int
    own_wall: int


def _rust_span_module(name, default_module):
    if name.startswith("GpuSurface."):
        method = name.split(".", 1)[1]
        if method in ("begin_frame", "end_frame", "clear", "read_pixels_bgra"):
            return "Present"
        if method in ("create_rust_scene", "create_scene", "create_path", "create_bitmap_bgra",
                      "create_geometry_group", "create_stroke_style", "create_stroked_path",
                      "retain_scene_overview"):
            return "GPU Upload"
        if method in ("draw_scene", "draw_sharp_scene", "draw_sharp_partial", "draw_scene_preview",
                      "request_sharp_scene", "sharp_status", "apply_document_night",
                      "release_document_night", "draw_bitmap", "fill_rect", "stroke_rect",
                      "set_transform", "resize"):
            return "GPU Worker"
    return default_module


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
        module = _rust_span_module(name, boundary.module)
        path = ("Rust " + name,) if module != boundary.module else parent.path + ("Rust " + name,)
        node = Call(module, path, start, end, cpu, own_cpu, own_wall)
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
    events = [(lane, name, start, end, None, None) for lane, name, start, end, _ in other]
    for call in calls:
        name = call.path[-1]
        lane = ("FFI" if name.startswith("PyO3 ") else
                "Rust CPU" if name.startswith("Rust ") else "Python CPU")
        events.append((lane, name, call.start, call.end, call.own_cpu, call.own_wall))
    return sorted(events, key=lambda event: event[2])


class TimeBar(QStyledItemDelegate):
    colors = {
        "Sharp": "#9f4766",
        "GPU": "#7364db",
        "GPU Worker": "#7364db",
        "GPU Upload": "#2f8e88",
        "Present": "#4d7c3f",
        "CPU Worker": "#d97724",
        "IPC": "#ba731d",
        "Parser": "#387bbc",
        "CPU Orchestrator": "#5865a8",
        "FFI": "#2f8e88",
        "Rust CPU": "#387bbc",
        "Python CPU": "#65758a",
    }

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
                             QColor(self.colors.get(lane, "#65758a")))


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
    module_headers = ("모듈 / 함수", "호출", "총 시간", "자체 시간", "CPU 시간", "비중")
    timeline_headers = ("레인", "이벤트", "시작", "소요 시간", "자체 CPU", "자체 Wall", "타임라인")

    def __init__(self, parent, headers, order):
        super().__init__(parent)
        self.setHeaderLabels(headers)
        header = self.header()
        header.setStretchLastSection(False)
        if headers == self.module_headers:
            header.setSectionResizeMode(0, QHeaderView.Stretch)
            for col, width in enumerate((72, 92, 92, 92, 68), start=1):
                header.setSectionResizeMode(col, QHeaderView.Interactive)
                self.setColumnWidth(col, width)
        elif headers == self.timeline_headers:
            self.setColumnWidth(0, 100)
            header.setSectionResizeMode(1, QHeaderView.Stretch)
            for col, width in enumerate((82, 86, 86, 86, 130), start=2):
                header.setSectionResizeMode(col, QHeaderView.Interactive)
                self.setColumnWidth(col, width)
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
        if not totals:
            return

        self_map = {}
        sub_cpu_map = defaultdict(int)
        sub_wall_map = defaultdict(int)
        all_keys = set()
        children_of = defaultdict(list)

        for (module, path), (calls, cpu, wall) in totals.items():
            full = (module,) + path
            self_map[full] = (calls, cpu, wall)
            for depth in range(1, len(full) + 1):
                key = full[:depth]
                all_keys.add(key)
                sub_cpu_map[key] += cpu
                sub_wall_map[key] += wall

        for key in all_keys:
            if len(key) > 1:
                children_of[key[:-1]].append(key)

        # Propagate call counts bottom-up for intermediate/module nodes that lack self_map entries.
        display_calls_map = {}
        for key in sorted(all_keys, key=len, reverse=True):
            self_calls = self_map[key][0] if key in self_map else 0
            if self_calls > 0:
                display_calls_map[key] = self_calls
            else:
                display_calls_map[key] = sum(display_calls_map[child] for child in children_of[key])

        grand_total_wall = sum(entry[2] for entry in totals.values())
        nodes = {}

        def add(key, parent):
            self_calls, self_cpu, self_wall = self_map.get(key, (0, 0, 0))
            sub_cpu = sub_cpu_map[key]
            sub_wall = sub_wall_map[key]
            display_calls = display_calls_map[key]
            share_text = format_share(sub_wall, grand_total_wall)
            item = TraceItem(parent, [
                key[-1],
                format_count(display_calls),
                format_duration_ns(sub_wall),
                format_duration_ns(self_wall) if (self_wall > 0 or key in self_map) else "—",
                format_duration_ns(sub_cpu) if sub_cpu > 0 else "—",
                share_text,
            ])
            sort_values = (display_calls, sub_wall, self_wall, sub_cpu, sub_wall)
            for col, sort_val in enumerate(sort_values, start=1):
                item.setData(col, TraceItem.sort_value, sort_val)
                item.setTextAlignment(col, Qt.AlignRight | Qt.AlignVCenter)
            tooltip = (
                f"{key[-1]}\n"
                f"총 시간: {sub_wall / 1e6:.3f} ms ({share_text})\n"
                f"자체 시간: {self_wall / 1e6:.3f} ms\n"
                f"CPU 시간: {sub_cpu / 1e6:.3f} ms (자체 {self_cpu / 1e6:.3f} ms)\n"
                f"호출: {format_count(display_calls)}회"
            )
            item.setToolTip(0, tooltip)
            nodes[key] = item
            item.setExpanded(key in expanded)

        for key in sorted(all_keys, key=len):
            parent = self if len(key) == 1 else nodes[key[:-1]]
            add(key, parent)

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
            elapsed_ns = max(0, end - start)
            item = TraceItem(self, [
                lane,
                name,
                format_offset_ns(start - origin),
                format_duration_ns(elapsed_ns),
                "—" if cpu is None else format_duration_ns(cpu),
                "—" if own_wall is None else format_duration_ns(own_wall),
            ])
            for column, value in enumerate((name, start, elapsed_ns, cpu, own_wall, start), start=1):
                item.setData(column, TraceItem.sort_value, value)
                if 2 <= column <= 5:
                    item.setTextAlignment(column, Qt.AlignRight | Qt.AlignVCenter)
            item.setData(6, Qt.UserRole, ((start - left) / width, (end - left) / width, lane))
