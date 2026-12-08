"""Function timings for the GUI thread, available from the source launcher."""
from pathlib import Path
import sys
from time import monotonic, perf_counter

try:
    import psutil
except ImportError:
    psutil = None

from PyQt5.QtCore import QAbstractTableModel, QItemSelectionModel, QSortFilterProxyModel, Qt, QTimer
from PyQt5.QtGui import QKeySequence
from PyQt5.QtWidgets import (
    QApplication, QDialog, QHBoxLayout, QHeaderView, QLabel, QPushButton,
    QShortcut, QTabWidget, QTableView, QVBoxLayout,
)
from .d2d_backend import frame_timing_stats, reset_frame_timings, set_frame_timing_enabled
from .render_memory import MIB, current_process_memory


def _worker_memory():
    if psutil is None:
        return None
    executables = {"leaflet-gpu-scene-worker.exe": "GPU 장면",
                   "leaflet-ocr.exe": "OCR", "rhwp.exe": "한글 문서"}
    commands = {"--gpu-scene-worker": "GPU 장면", "pdfeditor.gpu_scene_worker": "GPU 장면",
                "pdfeditor.ocr_subprocess": "OCR", "--ocr-render-worker": "CPU 렌더링",
                "pdfeditor.ocr_render_worker": "CPU 렌더링",
                "--home-preview-worker": "홈 미리보기", "--pdf-layout-worker": "문서 레이아웃"}
    try:
        children = psutil.Process().children(recursive=True)
    except psutil.Error:
        return None
    rows = []
    for process in children:
        try:
            with process.oneshot():
                role = executables.get(process.name().lower())
                if role is None:
                    role = next((commands[arg] for arg in process.cmdline()[1:] if arg in commands), None)
                if role is not None:
                    rows.append((role, process.pid, process.memory_info().rss))
        except psutil.Error:
            continue
    return sorted(rows)


def _merge_timings(first, second):
    if first is None:
        return second
    calls, own, total, minimum, maximum = first
    added, own_added, total_added, shortest, longest = second
    return calls + added, own + own_added, total + total_added, min(minimum, shortest), max(maximum, longest)


class FunctionProfile:
    def __init__(self, root):
        self.root = root
        self.names = {}
        self.rows = {}
        self.stack = []
        self.previous = None
        self.enabled = False

    def enable(self):
        self.previous = sys.getprofile()
        self.enabled = True
        sys.setprofile(self.record)

    def disable(self):
        if self.enabled:
            sys.setprofile(self.previous)
            self.enabled = False

    def clear(self):
        self.stack.clear()
        self.rows.clear()

    def record(self, frame, event, argument):
        if event in ('call', 'c_call'):
            name = None
            if event == 'call':
                code = frame.f_code
                if code not in self.names:
                    path = Path(code.co_filename)
                    self.names[code] = (f'{path.name}:{code.co_firstlineno}  {code.co_name}'
                                        if path.is_relative_to(self.root) and path.name != Path(__file__).name
                                        else None)
                name = self.names[code]
            else:
                module = getattr(argument, '__module__', None)
                if module is None:
                    module = type(getattr(argument, '__self__', None)).__module__
                if module == 'pdfeditor._path_packer':
                    name = f'Rust  {argument.__qualname__}'
            if name is not None or self.stack:
                self.stack.append([frame, event == 'c_call', name, perf_counter(), 0.0])
        elif self.stack and event in ('return', 'c_return', 'c_exception'):
            current, native, name, started, children = self.stack[-1]
            if current is not frame or native != (event != 'return'):
                return
            self.stack.pop()
            elapsed = (perf_counter() - started) * 1000
            if self.stack:
                self.stack[-1][4] += elapsed
            if name is not None:
                entry = (1, max(0., elapsed - children), elapsed, elapsed, elapsed)
                self.rows[name] = _merge_timings(self.rows.get(name), entry)


class FunctionTimings(QAbstractTableModel):
    headers = ("함수", "호출", "자체(ms)", "포함(ms)", "최소(ms)", "최대(ms)")
    descriptions = ("파일과 함수 이름", "표시 구간의 호출 횟수", "함수 자체에 걸린 시간의 합계",
                    "하위 호출을 포함한 시간의 합계", "단일 호출 최소 시간", "단일 호출 최대 시간")

    def __init__(self, parent):
        super().__init__(parent)
        self.rows = []
        self.notes = {}

    def replace(self, rows, notes=None):
        self.beginResetModel()
        self.rows = rows
        self.notes = notes or {}
        self.endResetModel()

    def rowCount(self, parent=None):
        return len(self.rows) if parent is None or not parent.isValid() else 0

    def columnCount(self, parent=None):
        return len(self.headers) if parent is None or not parent.isValid() else 0

    def headerData(self, section, orientation, role=Qt.DisplayRole):
        if orientation == Qt.Horizontal:
            if role == Qt.DisplayRole:
                return self.headers[section]
            if role == Qt.ToolTipRole:
                return self.descriptions[section]
        return super().headerData(section, orientation, role)

    def data(self, index, role=Qt.DisplayRole):
        if not index.isValid():
            return None
        column = index.column()
        value = self.rows[index.row()][column]
        if role == Qt.DisplayRole:
            return f"{value:.2f}" if column >= 2 else str(value)
        if role == Qt.UserRole:
            return value
        if role == Qt.ToolTipRole and column == 0:
            return self.notes.get(value, value)
        if role == Qt.TextAlignmentRole and column:
            return int(Qt.AlignRight | Qt.AlignVCenter)
        return None


class FunctionTable(QTableView):
    def __init__(self, parent):
        super().__init__(parent)
        self.timings = FunctionTimings(self)
        self.sorted_timings = QSortFilterProxyModel(self)
        self.sorted_timings.setSourceModel(self.timings)
        self.sorted_timings.setSortRole(Qt.UserRole)
        self.setModel(self.sorted_timings)
        self.setSelectionBehavior(QTableView.SelectRows)
        self.verticalHeader().hide()
        header = self.horizontalHeader()
        header.setSectionResizeMode(QHeaderView.Fixed)
        header.setSectionResizeMode(0, QHeaderView.Stretch)
        for column, width in enumerate((46, 69, 69, 69, 69), start=1):
            header.resizeSection(column, width)
        self.setSortingEnabled(True)
        self.sortByColumn(3, Qt.DescendingOrder)
        copy_shortcut = QShortcut(QKeySequence.Copy, self)
        copy_shortcut.setContext(Qt.WidgetWithChildrenShortcut)
        copy_shortcut.activated.connect(self.copy_selection)

    def show_timings(self, measurements):
        selection = self.selectionModel()
        selected = {index.data() for index in selection.selectedRows()}
        scroll_position = self.verticalScrollBar().value()
        rows = [(name, *timing) for name, timing in measurements.items()]
        notes = {name: f"{name} · 단일 호출 최대 {peak:.2f} ms"
                 for name, (_, _, _, _, peak) in measurements.items()}
        self.timings.replace(rows, notes)
        if selected:
            for row, (name, *_counts) in enumerate(rows):
                if name in selected:
                    index = self.sorted_timings.mapFromSource(self.timings.index(row, 0))
                    selection.select(index, QItemSelectionModel.Select | QItemSelectionModel.Rows)
        self.verticalScrollBar().setValue(scroll_position)

    def copy_selection(self):
        selected = sorted(index.row() for index in self.selectionModel().selectedRows())
        self.copy_rows(selected or None)

    def copy_rows(self, selected=None):
        model = self.sorted_timings
        rows = range(model.rowCount()) if selected is None else selected
        lines = ["\t".join(self.timings.headers)]
        for row in rows:
            lines.append("\t".join(model.index(row, column).data()
                                   for column in range(model.columnCount())))
        QApplication.clipboard().setText("\n".join(lines))


class FunctionInspector(QDialog):
    INTERVAL_MS = 1000

    def __init__(self, parent):
        super().__init__(parent)
        self.setWindowTitle("Leaflet · 개발용 함수 검사기")
        self.setAttribute(Qt.WA_QuitOnClose, False)
        self.resize(590, 410)
        self.root = Path(__file__).resolve().parent
        self.profile = FunctionProfile(self.root)
        self.running = False
        self._latest = {}
        self._totals = {}
        self._latest_seconds = 0.0
        self._total_seconds = 0.0
        self._sample_started = None
        self.tabs = QTabWidget(self)
        self.live_table = FunctionTable(self.tabs)
        self.total_table = FunctionTable(self.tabs)
        self.tabs.addTab(self.live_table, "실시간 (1초)")
        self.tabs.addTab(self.total_table, "실행 후 누적")

        self.toggle = QPushButton()
        self.toggle.clicked.connect(self.toggle_capture)
        reset = QPushButton("초기화")
        reset.clicked.connect(self.reset_capture)
        copy = QPushButton("표 복사")
        copy.clicked.connect(lambda: self.tabs.currentWidget().copy_rows())
        buttons = QHBoxLayout()
        buttons.addWidget(self.toggle)
        buttons.addWidget(reset)
        buttons.addWidget(copy)
        buttons.addStretch()
        layout = QVBoxLayout(self)
        note = QLabel("GUI 스레드 측정 · D2D EndDraw와 DXGI Present는 별도 표시")
        note.setWordWrap(True)
        layout.addWidget(note)
        self.memory_label = QLabel()
        self.memory_label.setWordWrap(True)
        layout.addWidget(self.memory_label)
        self.worker_memory = QLabel()
        self.worker_memory.setWordWrap(True)
        self.worker_memory.setTextInteractionFlags(Qt.TextSelectableByMouse)
        layout.addWidget(self.worker_memory)
        layout.addLayout(buttons)
        self.sample_label = QLabel()
        layout.addWidget(self.sample_label)
        layout.addWidget(self.tabs)
        self.tabs.currentChanged.connect(self._show_active_tab)
        self.timer = QTimer(self)
        self.timer.setSingleShot(True)
        self.timer.setInterval(self.INTERVAL_MS)
        self.timer.setTimerType(Qt.PreciseTimer)
        self.timer.timeout.connect(self.refresh)
        self.toggle_capture()

    def toggle_capture(self):
        if self.running:
            self.running = False
            self.toggle.setText("측정 재개")
            self.refresh()
            return
        self.running = True
        self.toggle.setText("일시 정지")
        self._show_active_tab()
        self._update_memory()
        self._start_sample()

    def _start_sample(self):
        self._sample_started = monotonic()
        set_frame_timing_enabled(True)
        self.profile.enable()
        self.timer.start()

    def _end_sample(self):
        self.timer.stop()
        self.profile.disable()
        set_frame_timing_enabled(False)
        elapsed = monotonic() - self._sample_started if self._sample_started is not None else 0.0
        self._sample_started = None
        return elapsed

    def _clear_sample(self):
        self.profile.clear()
        reset_frame_timings()

    def stop_capture(self):
        self.running = False
        self._end_sample()
        self._clear_sample()
        self.toggle.setText("측정 재개")

    def reset_capture(self):
        self._end_sample()
        self._clear_sample()
        self._latest.clear()
        self._totals.clear()
        self._latest_seconds = 0.0
        self._total_seconds = 0.0
        self._show_active_tab()
        if self.running:
            self._start_sample()

    def _show_active_tab(self):
        live = self.tabs.currentWidget() is self.live_table
        measurements = self._latest if live else self._totals
        self.tabs.currentWidget().show_timings(measurements)
        text = (f"최근 측정 구간 {self._latest_seconds:.2f}초" if live else
                f"검사기 시작 또는 초기화 후 측정 {self._total_seconds:.2f}초")
        if not self.running:
            text += " · 일시 정지"
        self.sample_label.setText(text)

    def _update_memory(self):
        ram = current_process_memory()
        tabs = getattr(self.parentWidget(), "_tabs", None)
        tab = tabs.currentWidget() if tabs is not None else None
        surface = getattr(getattr(tab, "view", None), "_d2d_surface", None)
        video = surface.video_memory() if surface is not None and surface.info.driver == "hardware" else None

        ram_text = "—" if ram is None else f"{ram[0] / MIB:,.1f} MiB"
        gpu_text = "—" if video is None else f"{video[1] / MIB:,.1f} MiB"
        self.memory_label.setText(f"Leaflet 본체 RAM {ram_text} · GPU 메모리 {gpu_text}")
        details = ["RAM은 Leaflet 본체 프로세스의 실제 메모리 상주량입니다. "
                   "별도 프로세스로 실행되는 워커의 RAM은 제외합니다."]
        if ram is not None:
            details.append(f"본체의 전용 커밋 메모리 {ram[1] / MIB:,.1f} MiB")
        if video is not None:
            details.append(f"현재 렌더러의 GPU 어댑터에서 Leaflet 프로세스에 할당된 메모리입니다. "
                           f"DXGI 예산 {video[0] / MIB:,.1f} MiB")
        self.memory_label.setToolTip("\n".join(details))
        workers = _worker_memory()
        if workers is None:
            self.worker_memory.setText("워커 RAM 측정 불가")
        elif not workers:
            self.worker_memory.setText("실행 중인 워커 없음")
        else:
            self.worker_memory.setText("워커 RAM · " + "  /  ".join(
                f"{role} #{pid} {resident / MIB:,.1f} MiB" for role, pid, resident in workers))
        self.worker_memory.setToolTip("프로세스별 실제 메모리 상주량입니다. "
                                      "GPU 장면 서비스의 작업 스레드는 같은 RAM을 공유합니다.")

    def refresh(self):
        if self._sample_started is None:
            return
        elapsed = self._end_sample()
        try:
            self._update_memory()
            latest = self.profile.rows.copy()
            for name, (calls, total, shortest, longest) in frame_timing_stats().items():
                latest[name] = (calls, total, total, shortest, longest)
            self._latest = latest
            self._latest_seconds = elapsed
            self._total_seconds += elapsed
            for name, sample in latest.items():
                self._totals[name] = _merge_timings(self._totals.get(name), sample)
            self._show_active_tab()
        finally:
            self._clear_sample()
            if self.running:
                self._start_sample()

    def closeEvent(self, event):
        self.stop_capture()
        super().closeEvent(event)
