"""Function timings for the GUI thread, available from the source launcher."""
from pathlib import Path
import sys
from time import monotonic, perf_counter_ns, thread_time_ns

try:
    import psutil
except ImportError:
    psutil = None

from PyQt5.QtCore import QAbstractTableModel, QItemSelectionModel, QSortFilterProxyModel, Qt, QTimer
from PyQt5.QtGui import QKeySequence
from PyQt5.QtWidgets import (
    QApplication, QComboBox, QDialog, QHBoxLayout, QHeaderView, QLabel, QPushButton,
    QShortcut, QStackedWidget, QTabWidget, QTableView, QVBoxLayout,
)
from . import dev_trace
from .dev_trace_view import Call, TraceTree, attach_rust, summarize, timeline_events
from .render_memory import MIB, current_process_memory


def _set_frame_timing_enabled(enabled):
    try:
        from . import _path_packer
        fn = getattr(_path_packer, "gpu_set_frame_timing_enabled", None)
        if fn is not None:
            fn(bool(enabled))
    except ImportError:
        pass
    legacy = sys.modules.get("pdfeditor.d2d_backend")
    if legacy is not None:
        legacy.set_frame_timing_enabled(enabled)


def _reset_frame_timings():
    try:
        from . import _path_packer
        fn = getattr(_path_packer, "gpu_reset_frame_timings", None)
        if fn is not None:
            fn()
    except ImportError:
        pass
    legacy = sys.modules.get("pdfeditor.d2d_backend")
    if legacy is not None:
        legacy.reset_frame_timings()


def _frame_timing_stats():
    stats = {}
    try:
        from . import _path_packer
        fn = getattr(_path_packer, "gpu_frame_timing_stats", None)
        if fn is not None:
            stats.update(fn())
    except ImportError:
        pass
    legacy = sys.modules.get("pdfeditor.d2d_backend")
    if legacy is not None:
        for name, timing in legacy.frame_timing_stats().items():
            if name in stats:
                c0, t0, mn0, mx0 = stats[name]
                c1, t1, mn1, mx1 = timing
                stats[name] = (c0 + c1, t0 + t1, min(mn0, mn1), max(mx0, mx1))
            else:
                stats[name] = timing
    return stats


def _raster_role(args):
    labels = {"reader": "리더 렌더링", "thumbnail": "썸네일", "ocr": "OCR 입력 이미지"}
    role = next((a.split("=", 1)[1] for a in args if a.startswith("--raster-role=")), "")
    slot = next((a.split("=", 1)[1] for a in args if a.startswith("--raster-slot=")), "")
    suffix = f" #{slot}" if role == "reader" and slot.isdecimal() else ""
    return f"CPU Worker{suffix} · {labels.get(role, 'PDF 렌더링')}"


def _worker_memory(pid=None, roles=None):
    if psutil is None:
        return None
    executables = {"leaflet-gpu-scene-worker.exe": "GPU 장면",
                   "leaflet-ocr.exe": "OCR", "rhwp.exe": "한글 문서"}
    commands = {"--gpu-scene-worker": "GPU 장면", "pdfeditor.gpu_scene_worker": "GPU 장면",
                "pdfeditor.ocr_subprocess": "OCR", "--pdf-raster-worker": "CPU 렌더링",
                "pdfeditor.pdf_raster_worker": "CPU 렌더링",
                "--home-preview-worker": "홈 미리보기", "--pdf-layout-worker": "문서 레이아웃"}
    try:
        children = (psutil.Process(pid) if pid else psutil.Process()).children(recursive=True)
    except psutil.Error:
        return None
    rows = []
    for process in children:
        try:
            with process.oneshot():
                role = executables.get(process.name().lower())
                if role is None:
                    args = process.cmdline()[1:]
                    role = next((commands[arg] for arg in args if arg in commands), None)
                    if role == "CPU 렌더링":
                        if roles is None:
                            from .raster_pool import pool
                            role = pool.describe(process.pid, process.ppid()) or _raster_role(args)
                        else:
                            role = roles.get(str(process.pid)) or roles.get(str(process.ppid())) or _raster_role(args)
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


_D2D_PRESENT_METHODS = frozenset({
    "begin_frame", "end_frame", "clear", "read_pixels_bgra",
})
_D2D_UPLOAD_METHODS = frozenset({
    "create_rust_scene", "create_scene", "create_path", "create_bitmap_bgra",
    "create_geometry_group", "create_stroke_style", "create_stroked_path",
    "retain_scene_overview", "_ensure_luminosity_table", "_path_array",
    "_python_path_array", "_gradient_stops", "_transfer_table",
    "_image_unpacker", "supports_packed_images",
})
_D2D_GPU_WORKER_METHODS = frozenset({
    "draw_scene", "draw_sharp_scene", "draw_sharp_partial", "draw_scene_preview",
    "apply_document_night", "release_document_night", "draw_bitmap",
    "fill_rect", "stroke_rect", "fill_path", "stroke_path",
    "fill_linear_gradient", "fill_radial_gradient", "push_clip_path", "pop_clip",
    "push_opacity_layer", "pop_layer", "begin_mask", "end_mask",
    "begin_composite_group", "end_composite_group", "begin_clip_group",
    "end_clip_group", "begin_composite_mask", "end_composite_mask",
    "set_transform", "draw_mesh", "draw_pattern", "draw_backdrop_bitmap",
})
_PARSER_MODULES = frozenset({
    "rust_scene_compiler", "mupdf_path", "gpu_raster", "gpu_alpha", "gpu_color",
    "gpu_regions", "gpu_viewport", "scene_cache_packet", "scene_disk_cache",
    "scene_memory_cache", "scene_transfer", "scene_worker_result",
    "gpu_scene_worker", "core", "hwpx", "hwpx_memo_location", "eps",
    "outline_import", "file_digest", "document_snapshot", "existing_images",
    "text_regions", "paragraph_text", "layout_text", "layout_copy", "ocr",
    "ocr_page_source", "ocr_subprocess", "vl",
    "conversions", "compression", "compression_core", "raster_buffer",
})
_ORCHESTRATOR_MODULES = frozenset({
    "reader_widget", "reader_prefetch", "reader_raster", "reader_view",
    "viewer", "navigation", "wheel_pan", "zoom_limits", "render_memory",
    "native_scene_service", "process_workspace", "gpu_report",
    "sidebar_thumbnail_worker", "home_preview_worker", "layout_worker",
})
_EDITOR_MODULES = frozenset({
    "editing", "annots", "annotation_manager", "annotation_store",
    "annotation_ui", "editor_objects", "editor_object_ui", "editor_workspace",
    "inline_text", "selection", "textsel", "object_snapping", "artboards",
    "pages", "page_organizer", "crop_dialog", "page_setup_dialog",
    "page_ranges", "printing", "save_options", "save_options_core",
    "save_transaction", "document_tools", "hwpx_tab",
})


def classify_logical_module(package, func_name, is_c_call=False, qualname=None):
    if is_c_call:
        qn = qualname or ""
        if qn.startswith("GpuSurface."):
            method = qn.split(".", 1)[1]
            if method in _D2D_PRESENT_METHODS:
                return "Present"
            if method in _D2D_UPLOAD_METHODS:
                return "GPU Upload"
            if method in _D2D_GPU_WORKER_METHODS:
                return "GPU Worker"
            return "CPU Orchestrator"
        if qn.startswith(("GpuScene.", "GpuBitmap.", "GpuPath.", "GpuStrokeStyle.", "GpuStagedUpload.")):
            return "GPU Upload"
        if qn.startswith("gpu_document_night_"):
            return "GPU Worker"
        if qn.startswith(("probe_gpu_backend", "gpu_")):
            return "CPU Orchestrator"
        return "CPU Orchestrator" if qn.startswith(("Reader", "reader_")) else "Parser"
    if package is None:
        return "Other"
    if package.startswith("_"):
        return "Other"
    if package == "d2d_backend":
        if func_name in _D2D_PRESENT_METHODS:
            return "Present"
        if func_name in _D2D_UPLOAD_METHODS:
            return "GPU Upload"
        if func_name in _D2D_GPU_WORKER_METHODS:
            return "GPU Worker"
        return "CPU Orchestrator"
    if package == "gpu_scene_stage":
        return "GPU Upload"
    if package == "document_night":
        return "GPU Worker"
    if package == "pdf_raster_worker":
        return "CPU Worker"
    if package in _PARSER_MODULES:
        return "Parser"
    if package in _ORCHESTRATOR_MODULES:
        return "CPU Orchestrator"
    if package in _EDITOR_MODULES:
        return "Editor"
    return "UI / App"


class FunctionProfile:
    def __init__(self, root):
        self.root = root
        self.names = {}
        self.calls = []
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
        self.calls.clear()

    def record(self, frame, event, argument):
        if event in ('call', 'c_call'):
            name = module = None
            if event == "call":
                code = frame.f_code
                if code not in self.names:
                    path = Path(code.co_filename)
                    identity = (None, None)
                    if path.is_relative_to(self.root) and not path.name.startswith(
                            ("dev_function_inspector", "dev_trace")):
                        package = path.relative_to(self.root).parts[0].split(".")[0]
                        logical = classify_logical_module(package, code.co_name)
                        row_name = f"{path.name}:{code.co_firstlineno}  {code.co_name}"
                        call_label = f"{code.co_name}  ({path.name}:{code.co_firstlineno})"
                        identity = row_name, call_label, logical
                    else:
                        identity = None, None, None
                    self.names[code] = identity
                name, call_label, module = self.names[code]
            else:
                owner = getattr(argument, "__module__", None)
                if owner is None:
                    owner = type(getattr(argument, "__self__", None)).__module__
                if owner == "pdfeditor._path_packer":
                    name = f"Rust  {argument.__qualname__}"
                    call_label = f"PyO3 {argument.__qualname__}"
                    module = classify_logical_module(None, None, is_c_call=True, qualname=argument.__qualname__)
                else:
                    call_label = None
            if name is not None or self.stack:
                parent = next((item[6] for item in reversed(self.stack) if item[6] and item[7] == module), ())
                path = parent + (call_label,) if name is not None else ()
                self.stack.append([frame, event == "c_call", name, perf_counter_ns(),
                                   0, thread_time_ns(), path, module, 0])
        elif self.stack and event in ("return", "c_return", "c_exception"):
            current, native, name, start, children, cpu_start, path, module, child_cpu = self.stack[-1]
            if current is not frame or native != (event != "return"):
                return
            self.stack.pop()
            end = perf_counter_ns()
            elapsed = end - start
            cpu = thread_time_ns() - cpu_start
            if self.stack:
                self.stack[-1][4] += elapsed
                self.stack[-1][8] += cpu
            if name is not None:
                own_wall = max(0, elapsed - children)
                own_cpu = max(0, cpu - child_cpu)
                wall_ms = elapsed / 1e6
                entry = (1, own_wall / 1e6, wall_ms, wall_ms, wall_ms)
                self.rows[name] = _merge_timings(self.rows.get(name), entry)
                if len(self.calls) < 16384:
                    self.calls.append(Call(module, path, start, end, cpu, own_cpu, own_wall))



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
        self.resize(800, 470)
        self.root = Path(__file__).resolve().parent
        self.profile = FunctionProfile(self.root)
        self.running = False
        self._latest = {}
        self._totals = {}
        self._latest_seconds = 0.0
        self._total_seconds = 0.0
        self._sample_started = None
        self.tabs = QTabWidget(self)
        self._modules = {}
        self._module_totals = {}
        self._timeline = []
        self._live_events = []
        self._pending_events = []
        self._trace_origin = 0
        self._rust_trace = None
        self.live_tab = QStackedWidget(self.tabs)
        self.total_tab = QStackedWidget(self.tabs)
        for tab in (self.live_tab, self.total_tab):
            modules = TraceTree(tab, TraceTree.module_headers, Qt.DescendingOrder)
            modules.sortByColumn(2, Qt.DescendingOrder)
            tab.addWidget(modules)
            tab.addWidget(FunctionTable(tab))
            tab.addWidget(TraceTree(tab, TraceTree.timeline_headers, Qt.AscendingOrder))
        self.live_table = self.live_tab.widget(1)
        self.total_table = self.total_tab.widget(1)
        self.tabs.addTab(self.live_tab, "실시간 (1초)")
        self.tabs.addTab(self.total_tab, "실행 후 누적")
        self.display = QComboBox(self)
        self.display.addItems(["모듈별", "함수별", "타임라인"])
        self.display.setAccessibleName("검사기 표시 방식")
        self.display.currentIndexChanged.connect(self._show_active_tab)

        self.toggle = QPushButton()
        self.toggle.clicked.connect(self.toggle_capture)
        reset = QPushButton("초기화")
        reset.clicked.connect(self.reset_capture)
        copy = QPushButton("표 복사")
        copy.clicked.connect(lambda: self.tabs.currentWidget().currentWidget().copy_rows())
        buttons = QHBoxLayout()
        buttons.addWidget(self.toggle)
        buttons.addWidget(reset)
        buttons.addWidget(copy)
        buttons.addWidget(self.display)
        buttons.addStretch()
        layout = QVBoxLayout(self)
        note = QLabel("논리 모듈별(Parser · CPU Orchestrator · CPU Worker · GPU Upload · GPU Worker · Present) "
                      "호출 트리와 시간 비율입니다. 선명화는 요청부터 완료까지의 경과 시간입니다.")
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
            dev_trace.set_capture(False)
            return
        self.running = True
        self.toggle.setText("일시 정지")
        if not self._trace_origin:
            self._trace_origin = perf_counter_ns()
        dev_trace.set_capture(True)
        self._show_active_tab()
        self._update_memory()
        self._start_sample()

    def _start_sample(self):
        self._sample_started = monotonic()
        _set_frame_timing_enabled(True)
        try:
            from . import _path_packer
            self._rust_trace = getattr(_path_packer, "reader_trace_end", None)
            if self._rust_trace is not None:
                _path_packer.reader_trace_begin()
        except ImportError:
            pass
        self.profile.enable()
        self.timer.start()

    def _end_sample(self):
        self.timer.stop()
        self.profile.disable()
        _set_frame_timing_enabled(False)
        elapsed = monotonic() - self._sample_started if self._sample_started is not None else 0.0
        self._sample_started = None
        return elapsed

    def _clear_sample(self):
        self.profile.clear()
        _reset_frame_timings()

    def stop_capture(self):
        self.running = False
        self._end_sample()
        if self._rust_trace is not None:
            self._rust_trace()
        dev_trace.set_capture(False)
        self._clear_sample()
        self.toggle.setText("측정 재개")

    def reset_capture(self):
        self._end_sample()
        self._clear_sample()
        self._latest.clear()
        self._totals.clear()
        self._modules.clear()
        self._module_totals.clear()
        self._timeline.clear()
        self._live_events.clear()
        self._pending_events.clear()
        self._trace_origin = perf_counter_ns()
        dev_trace.set_capture(False)
        dev_trace.drain()
        if self.running:
            dev_trace.set_capture(True)
        self._latest_seconds = 0.0
        self._total_seconds = 0.0
        self.live_table.show_timings(self._latest)
        self.total_table.show_timings(self._totals)
        self._show_active_tab()
        if self.running:
            self._start_sample()

    def _show_active_tab(self):
        tab = self.tabs.currentWidget()
        live = tab is self.live_tab
        view = self.display.currentIndex()
        tab.setCurrentIndex(view)
        pending = self._pending_events
        if view == 0:
            measurements = (self._modules if live else self._module_totals).copy()
            for lane, label, start, end, owner in pending:
                mod = owner or ("GPU Worker" if lane == "Sharp" else "CPU Worker #0")
                key = (mod, ("진행 중", label))
                row = list(measurements.get(key, (0, 0, 0)))
                row[0] += 1
                row[2] += max(0, end - start)
                measurements[key] = row
            tab.currentWidget().show_modules(measurements)
        elif view == 1:
            tab.currentWidget().show_timings(self._latest if live else self._totals)
        else:
            events = (self._live_events if live else self._timeline) + timeline_events([], pending)
            events = sorted(events, key=lambda event: event[2])[-2000:]
            tab.currentWidget().show_events(events, self._trace_origin)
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

        self._show_memory(ram, video, _worker_memory())

    def _show_memory(self, ram, video, workers):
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
            calls = self.profile.calls
            if self._rust_trace is not None:
                attach_rust(calls, self._rust_trace())
            self._pending_events = dev_trace.sharp_pending() + dev_trace.worker_pending()
            self._apply_sample(elapsed, calls, self.profile.rows.copy(),
                               dev_trace.drain(), _frame_timing_stats())
        finally:
            self._clear_sample()
            if self.running:
                self._start_sample()

    def _apply_sample(self, elapsed, calls, latest, other, host_timings):
        self._modules = summarize(calls)
        for lane, label, start, end, owner in other:
            elapsed_ns = max(0, end - start)
            if lane == "GPU":
                key = (owner or "GPU Worker", (label,))
            elif lane == "Sharp":
                key = (owner or "GPU Worker", ("선명화", label))
            else:
                key = (owner or "CPU Worker #0", (label,))
            row = self._modules[key]
            row[0] += 1
            row[2] += elapsed_ns
        if host_timings:
            end_frame_key = None
            for key in self._modules:
                if key[0] == "Present" and key[1] and key[1][-1].startswith(("end_frame", "PyO3 GpuSurface.end_frame", "Rust GpuSurface.end_frame")):
                    end_frame_key = key
                    break
            host_total_ns = 0
            for name, (count, total_ms, shortest_ms, longest_ms) in host_timings.items():
                total_ns = max(0, int(round(total_ms * 1_000_000)))
                host_total_ns += total_ns
                target_key = ("Present", end_frame_key[1] + (name,)) if end_frame_key is not None else ("Present", (name,))
                row = self._modules[target_key]
                row[0] += count
                row[2] += total_ns
            if end_frame_key is not None and host_total_ns > 0:
                self._modules[end_frame_key][2] = max(0, self._modules[end_frame_key][2] - host_total_ns)
        for key, sample in self._modules.items():
            previous = self._module_totals.get(key, (0, 0, 0))
            self._module_totals[key] = [old + new for old, new in zip(previous, sample)]
        self._live_events = timeline_events(calls, other)[-2000:]
        self._timeline = sorted(self._timeline + self._live_events,
                                key=lambda event: event[2])[-2000:]
        for name, (calls, total, shortest, longest) in host_timings.items():
            latest[name] = (calls, total, total, shortest, longest)
        self._latest = latest
        self._latest_seconds = elapsed
        self._total_seconds += elapsed
        for name, sample in latest.items():
            self._totals[name] = _merge_timings(self._totals.get(name), sample)
        self.live_table.show_timings(self._latest)
        self.total_table.show_timings(self._totals)
        self._show_active_tab()

    def closeEvent(self, event):
        self.stop_capture()
        super().closeEvent(event)
