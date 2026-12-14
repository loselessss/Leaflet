"""Development-only profiler. Qt pipes publish ranges in a shared event ring."""
import json
import mmap
import os
from pathlib import Path
import struct
import sys
import threading
from time import monotonic, perf_counter_ns
import uuid

from PyQt5.QtCore import QObject, QProcess, QTimer, Qt, pyqtSignal
from PyQt5.QtWidgets import QApplication

from . import dev_trace
from .dev_function_inspector import (
    FunctionInspector, _frame_timing_stats, _merge_timings, _reset_frame_timings,
    _set_frame_timing_enabled, _worker_memory, classify_logical_module,
)
from .dev_trace_view import Call, attach_rust
from .render_memory import current_process_memory

RECORD = struct.Struct("<QQQ")
SIZE = RECORD.size * 524288
ROOT = Path(__file__).resolve().parent


class ProfileHost(QObject):
    def __init__(self, window):
        super().__init__(QApplication.instance())
        from . import _path_packer
        self.native = _path_packer
        self.window = window
        self.name = "Local\\LeafletProfiler-" + uuid.uuid4().hex
        self.mapping = mmap.mmap(-1, SIZE, tagname=self.name)
        self.recorder = _path_packer.ProfileRecorder(self.mapping, str(ROOT))
        self.running = False
        self.epoch = 0
        self.inflight = 0
        self.timer = QTimer(self, interval=1000)
        self.timer.timeout.connect(self.publish)
        self.process = proc = QProcess(self)
        proc.setWorkingDirectory(str(ROOT.parent))
        proc.readyReadStandardOutput.connect(self.commands)
        proc.finished.connect(self.stop)
        proc.errorOccurred.connect(self.stop)
        proc.start(sys.executable, ["-u", "-m", "pdfeditor.dev_profile_process", self.name])

    def commands(self):
        proc = self.process
        while proc.canReadLine():
            line = bytes(proc.readLine()).split()
            if not line:
                continue
            if line[0] == b"ack" and len(line) == 2 and line[1].isdigit():
                self.recorder.acknowledge(int(line[1]))
                self.inflight = max(0, self.inflight - 1)
            elif line == [b"start"] and not self.running:
                dev_trace.set_capture(True)
                self.running = True
                self.begin()
                self.timer.start()
            elif line == [b"pause"] and self.running:
                self.publish(resume=False)
            elif line == [b"reset"]:
                active = self.running
                if active:
                    self.publish(resume=False)
                self.epoch += 1
                if active:
                    dev_trace.set_capture(True)
                    self.running = True
                    self.begin()
                    self.timer.start()

    def begin(self):
        _reset_frame_timings()
        _set_frame_timing_enabled(True)
        self.native.reader_trace_begin()
        self.started = monotonic()
        self.previous = sys.getprofile()
        sys.setprofile(self.recorder)

    def stop(self, *_):
        self.timer.stop()
        if self.running:
            if sys.getprofile() is self.recorder:
                sys.setprofile(self.previous)
            self.running = False
            self.native.reader_trace_end()
            _set_frame_timing_enabled(False)
            dev_trace.set_capture(False)

    def publish(self, resume=True):
        if not self.running:
            return
        # A slow consumer may extend this sample. Never block the GUI on a
        # full pipe or reuse an unacknowledged region of the ring.
        if resume and self.inflight >= 2:
            return
        sys.setprofile(self.previous)
        elapsed = monotonic() - self.started
        _set_frame_timing_enabled(False)
        first, end, lost, symbols = self.recorder.publish()
        native = self.native.reader_trace_end()
        tabs = getattr(self.window, "_tabs", None)
        tab = tabs.currentWidget() if tabs is not None else None
        surface = getattr(getattr(tab, "view", None), "_d2d_surface", None)
        video = surface.video_memory() if surface is not None and surface.info.driver == "hardware" else None
        from .raster_pool import pool
        roles = {}
        for slot in pool.slots:
            proc = slot.process
            if proc is not None:
                roles[proc.pid] = pool.describe(proc.pid)
        packet = dict(pid=os.getpid(), roles=roles, epoch=self.epoch, elapsed=elapsed, first=first, end=end, lost=lost,
                      symbols=symbols, native=native, other=dev_trace.drain(),
                      pending=dev_trace.sharp_pending() + dev_trace.worker_pending(),
                      host=_frame_timing_stats(), memory=[current_process_memory(), video])
        self.inflight += 1
        self.process.write(json.dumps(packet, separators=(",", ":")).encode() + b"\n")
        if resume:
            self.begin()
        else:
            self.running = False
            self.timer.stop()
            dev_trace.set_capture(False)

    def shutdown(self):
        self.stop()
        self.process.closeWriteChannel()
        if not self.process.waitForFinished(1200):
            self.process.kill()
            self.process.waitForFinished(500)
        self.recorder = None
        self.mapping.close()


def register_symbols(symbols, items):
    for ident, path, name, line in items:
        if path:
            file = Path(path).name
            module = classify_logical_module(Path(path).parts[0].split(".")[0], name)
            symbols[ident] = (f"{file}:{line}  {name}", f"{name}  ({file}:{line})", module)
        else:
            module = classify_logical_module(None, None, is_c_call=True, qualname=name)
            symbols[ident] = ("Rust  " + name, "PyO3 " + name, module)


def aggregate(mapping, first, end, symbols):
    stack, calls, rows = [], [], {}
    capacity = len(mapping) // RECORD.size
    for index in range(first, end):
        ident, now, cpu = RECORD.unpack_from(mapping, index % capacity * RECORD.size)
        if ident:
            name, label, module = symbols.get(ident, (None, None, None))
            path = ()
            if name:
                parent = next((s[2] for s in reversed(stack) if s[1] == module), ())
                path = parent + (label,)
            stack.append([name, module, path, now, cpu, 0, 0])
        elif stack:
            name, module, path, start, cpu_start, children, child_cpu = stack.pop()
            wall, thread = now - start, cpu - cpu_start
            if stack:
                stack[-1][5] += wall
                stack[-1][6] += thread
            if name:
                own = max(0, wall - children)
                ms = wall / 1e6
                rows[name] = _merge_timings(rows.get(name), (1, own / 1e6, ms, ms, ms))
                calls.append(Call(module, path, start, now, thread, max(0, thread-child_cpu), own))
    return calls, rows


class RemoteInspector(FunctionInspector):
    received = pyqtSignal(bytes)

    def __init__(self, mapping):
        self.mapping = mapping
        self.symbols = {}
        self.epoch = self.lost = 0
        super().__init__(None)
        self.received.connect(self.receive)
        self.setAttribute(Qt.WA_QuitOnClose, True)

    def toggle_capture(self):
        self.running = not self.running
        self.toggle.setText("일시 정지" if self.running else "기록 재개")
        if not self._trace_origin:
            self._trace_origin = perf_counter_ns()
        print("start" if self.running else "pause", flush=True)
        self._show_active_tab()

    def reset_capture(self):
        self.epoch += 1
        self.lost = 0
        print("reset", flush=True)
        active, self.running = self.running, False
        super().reset_capture()
        self.running = active
        self._show_active_tab()

    def receive(self, data):
        if not data:
            QApplication.quit()
            return
        packet = json.loads(data)
        register_symbols(self.symbols, packet["symbols"])
        if packet["epoch"] != self.epoch:
            print("ack", packet["end"], flush=True)
            return
        calls, rows = aggregate(self.mapping, packet["first"], packet["end"], self.symbols)
        print("ack", packet["end"], flush=True)
        self.lost += packet["lost"]
        self._show_memory(*packet["memory"], _worker_memory(packet["pid"], packet["roles"]))
        self._pending_events = packet["pending"]
        attach_rust(calls, packet["native"])
        self._apply_sample(packet["elapsed"], calls, rows, packet["other"], packet["host"])

    def _show_active_tab(self):
        super()._show_active_tab()
        if self.lost:
            self.sample_label.setText(self.sample_label.text() + f" · 누락 이벤트 {self.lost:,}건")

    def closeEvent(self, event):
        event.accept()
        QApplication.quit()


def read_pipe(send):
    pending = bytearray()
    while chunk := os.read(0, 65536):
        pending.extend(chunk)
        while (pos := pending.find(b"\n")) >= 0:
            send(bytes(pending[:pos]))
            del pending[:pos+1]
    send(b"")


def main():
    app = QApplication([])
    with mmap.mmap(-1, SIZE, tagname=sys.argv[1], access=mmap.ACCESS_READ) as mapping:
        inspector = RemoteInspector(mapping)
        inspector.show()
        threading.Thread(target=read_pipe, args=(inspector.received.emit,), daemon=True).start()
        return app.exec_()


if __name__ == "__main__":
    sys.exit(main())
