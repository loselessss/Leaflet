"""Function timings for the GUI thread, available from the source launcher."""
import cProfile
from pathlib import Path
import pstats

from PyQt5.QtCore import QAbstractTableModel, QItemSelectionModel, QSortFilterProxyModel, Qt, QTimer
from PyQt5.QtGui import QKeySequence
from PyQt5.QtWidgets import (
    QApplication, QDialog, QHBoxLayout, QHeaderView, QLabel, QPushButton,
    QShortcut, QTableView, QVBoxLayout,
)
from .d2d_backend import frame_timing_stats, reset_frame_timings, set_frame_timing_enabled


class FunctionTimings(QAbstractTableModel):
    headers = ("함수", "호출", "자체(ms)", "포함(ms)")
    descriptions = ("파일과 함수 이름", "호출 횟수", "함수 자체에 걸린 누적 시간",
                    "하위 호출을 포함한 누적 시간")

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


class FunctionInspector(QDialog):
    def __init__(self, parent):
        super().__init__(parent)
        self.setWindowTitle("Leaflet · 개발용 함수 검사기")
        self.setAttribute(Qt.WA_QuitOnClose, False)
        self.resize(590, 410)
        self.root = Path(__file__).resolve().parent
        self.profile = cProfile.Profile()
        self.running = False
        self.timings = FunctionTimings(self)
        self.sorted_timings = QSortFilterProxyModel(self)
        self.sorted_timings.setSourceModel(self.timings)
        self.sorted_timings.setSortRole(Qt.UserRole)
        self.table = QTableView()
        self.table.setModel(self.sorted_timings)
        self.table.setSelectionBehavior(QTableView.SelectRows)
        self.table.verticalHeader().hide()
        header = self.table.horizontalHeader()
        header.setSectionResizeMode(QHeaderView.Fixed)
        header.setSectionResizeMode(0, QHeaderView.Stretch)
        for column, width in enumerate((54, 72, 72), start=1):
            header.resizeSection(column, width)
        self.table.setSortingEnabled(True)
        self.table.sortByColumn(3, Qt.DescendingOrder)
        copy_shortcut = QShortcut(QKeySequence.Copy, self.table)
        copy_shortcut.activated.connect(self.copy_selection)
        self.toggle = QPushButton()
        self.toggle.clicked.connect(self.toggle_capture)
        reset = QPushButton("초기화")
        reset.clicked.connect(self.reset_capture)
        copy = QPushButton("표 복사")
        copy.clicked.connect(lambda: self.copy_table())
        buttons = QHBoxLayout()
        buttons.addWidget(self.toggle)
        buttons.addWidget(reset)
        buttons.addWidget(copy)
        buttons.addStretch()
        layout = QVBoxLayout(self)
        note = QLabel("GUI 스레드 누적 시간 · D2D EndDraw와 DXGI Present는 별도 표시")
        note.setWordWrap(True)
        layout.addWidget(note)
        layout.addLayout(buttons)
        layout.addWidget(self.table)
        self.timer = QTimer(self)
        self.timer.timeout.connect(self.refresh)
        self.toggle_capture()

    def toggle_capture(self):
        self.running = not self.running
        if self.running:
            set_frame_timing_enabled(True)
            self.profile.enable()
            self.timer.start(1500)
            self.toggle.setText("일시 정지")
        else:
            self.stop_capture()
            self.refresh()

    def stop_capture(self):
        self.profile.disable()
        set_frame_timing_enabled(False)
        self.running = False
        self.timer.stop()
        self.toggle.setText("측정 재개")

    def reset_capture(self):
        self.profile.disable()
        self.profile.clear()
        reset_frame_timings()
        self.refresh()

    def copy_selection(self):
        selected = sorted(index.row() for index in self.table.selectionModel().selectedRows())
        self.copy_table(selected or None)

    def copy_table(self, selected=None):
        model = self.sorted_timings
        rows = range(model.rowCount()) if selected is None else selected
        lines = ["\t".join(self.timings.headers)]
        for row in rows:
            lines.append("\t".join(model.index(row, column).data()
                                   for column in range(model.columnCount())))
        QApplication.clipboard().setText("\n".join(lines))

    def refresh(self):
        self.profile.disable()
        try:
            rows = []
            if self.profile.getstats():
                for (filename, line, name), (_, calls, own, total, _) in pstats.Stats(self.profile).stats.items():
                    path = Path(filename)
                    if path.is_relative_to(self.root) and path.name != Path(__file__).name:
                        rows.append((f"{path.name}:{line}  {name}", calls, own * 1000, total * 1000))
            notes = {}
            for name, (calls, total, peak) in frame_timing_stats().items():
                rows.append((name, calls, total, total))
                notes[name] = f"{name} · 단일 호출 최대 {peak:.2f} ms"
            selection = self.table.selectionModel()
            selected = {index.data() for index in selection.selectedRows()}
            self.timings.replace(rows, notes)
            if selected:
                for row, (name, *_counts) in enumerate(rows):
                    if name in selected:
                        index = self.sorted_timings.mapFromSource(self.timings.index(row, 0))
                        selection.select(index, QItemSelectionModel.Select | QItemSelectionModel.Rows)
        finally:
            if self.running:
                self.profile.enable()

    def closeEvent(self, event):
        self.stop_capture()
        super().closeEvent(event)
