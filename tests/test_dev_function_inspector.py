import os
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from PyQt5.QtCore import Qt
from PyQt5.QtTest import QSignalSpy
from PyQt5.QtWidgets import QApplication, QWidget

from pdfeditor import d2d_backend
from pdfeditor.dev_function_inspector import FunctionInspector, FunctionProfile
from pdfeditor.render_memory import MIB


class FunctionInspectorTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
        cls.app = QApplication.instance() or QApplication([])
        cls.app.setQuitOnLastWindowClosed(False)

    def test_live_samples_and_cumulative_tab_keep_separate_timings(self):
        with patch.object(d2d_backend, "_frame_timings", {}):
            inspector = FunctionInspector(None)
            self.addCleanup(inspector.close)
            self.assertEqual(inspector.timer.interval(), 1000)
            namespace = {}
            code = compile("def probe():\n    return sum(range(20))",
                           str(inspector.root / "_inspector_probe.py"), "exec")
            exec(code, namespace)
            probe = namespace["probe"]

            def row_for(table, name):
                model = table.model()
                return next(row for row in range(model.rowCount())
                            if model.index(row, 0).data().endswith(name))

            def calls_for(table, name):
                return table.model().index(row_for(table, name), 1).data(Qt.UserRole)

            live = inspector.live_table
            total = inspector.total_table
            probe()
            probe()
            d2d_backend._frame_timings["DXGI Present"] = (2, 5.0, 2.0, 3.0)
            changed = QSignalSpy(live.timings.modelReset)
            self.assertTrue(changed.wait(4000))
            self.assertEqual(calls_for(live, "probe"), 2)

            probe()
            d2d_backend._frame_timings["DXGI Present"] = (1, 4.0, 4.0, 4.0)
            inspector.refresh()
            self.assertEqual(calls_for(live, "probe"), 1)
            self.assertEqual(calls_for(live, "DXGI Present"), 1)

            inspector.tabs.setCurrentWidget(total)
            self.assertEqual(calls_for(total, "probe"), 3)
            self.assertEqual(calls_for(total, "DXGI Present"), 3)
            frame_row = row_for(total, "DXGI Present")
            self.assertEqual(total.model().index(frame_row, 2).data(Qt.UserRole), 9.0)
            self.assertEqual(total.model().index(frame_row, 4).data(Qt.UserRole), 2.0)
            self.assertEqual(total.model().index(frame_row, 5).data(Qt.UserRole), 4.0)
            self.assertIn("4.00 ms", total.model().index(frame_row, 0).data(Qt.ToolTipRole))
            total.sortByColumn(2, Qt.AscendingOrder)
            self.assertEqual(row_for(total, "DXGI Present"), total.model().rowCount() - 1)
            total.sortByColumn(2, Qt.DescendingOrder)
            frame_row = row_for(total, "DXGI Present")
            self.assertEqual(frame_row, 0)
            total.selectRow(frame_row)
            total.copy_selection()
            self.assertEqual(self.app.clipboard().text().splitlines()[1],
                             "DXGI Present\t3\t9.00\t9.00\t2.00\t4.00")

            inspector.toggle_capture()
            self.assertFalse(inspector.timer.isActive())
            inspector.reset_capture()
            self.assertEqual(total.model().rowCount(), 0)
            inspector.tabs.setCurrentWidget(live)
            self.assertEqual(live.model().rowCount(), 0)

    def test_rust_module_function_and_bound_method_have_named_rows(self):
        from pathlib import Path
        from pdfeditor._path_packer import ReaderLayout, reader_vector_scale

        profile = FunctionProfile(Path(__file__).resolve().parent)
        layout = ReaderLayout([], 1.0)
        profile.enable()
        try:
            reader_vector_scale(2.0, 1.0, 64.0)
            layout.geometry()
        finally:
            profile.disable()
        for name in ('Rust  reader_vector_scale', 'Rust  ReaderLayout.geometry'):
            calls, own, total, _, _ = profile.rows[name]
            self.assertEqual(calls, 1)
            self.assertGreaterEqual(total, own)

    def test_trace_attributes_nested_rust_cpu_to_one_owner(self):
        from pdfeditor.dev_trace_view import Call, attach_rust, summarize, timeline_events

        path = ("Python paint", "PyO3 reader_draw")
        calls = [Call("Reader", path[:-1], 0, 120, 90, 20, 20),
                 Call("Reader", path, 10, 110, 70, 70, 100)]
        attach_rust(calls, [("Plan", 20, 90, 60), ("Bounds", 40, 60, 15)])
        totals = summarize(calls)
        self.assertEqual(totals["Reader", path], [1, 10, 30])
        self.assertEqual(totals["Reader", path + ("Rust Plan",)], [1, 45, 50])
        self.assertEqual(totals["Reader", path + ("Rust Plan", "Rust Bounds")], [1, 15, 20])
        self.assertEqual(sum(row[1] for row in totals.values()), 90)
        events = timeline_events(calls, [("GPU", "DX12 draw", 50, 80, None)])
        self.assertEqual([event[0] for event in events],
                         ["Python CPU", "FFI", "Rust CPU", "Rust CPU", "GPU"])
        self.assertIsNone(events[-1][4])

    def test_memory_label_refreshes_ram_and_active_gpu_separately(self):
        parent = QWidget()
        self.addCleanup(parent.close)
        parent._tabs = Mock()
        surface = Mock(info=SimpleNamespace(driver="hardware"))
        surface.video_memory.side_effect = [(1024 * MIB, 82 * MIB), (1024 * MIB, 98 * MIB)]
        view = SimpleNamespace(_d2d_surface=surface)
        parent._tabs.currentWidget.return_value = SimpleNamespace(view=view)
        samples = [(250 * MIB, 300 * MIB), (260 * MIB, 310 * MIB), None]
        with patch("pdfeditor.dev_function_inspector.current_process_memory", side_effect=samples):
            inspector = FunctionInspector(parent)
            self.addCleanup(inspector.close)
            self.assertIn("RAM 250.0 MiB · GPU 메모리 82.0 MiB", inspector.memory_label.text())
            self.assertIn("300.0 MiB", inspector.memory_label.toolTip())
            inspector.refresh()
            self.assertIn("RAM 260.0 MiB · GPU 메모리 98.0 MiB", inspector.memory_label.text())
            view._d2d_surface = None
            inspector.refresh()
            self.assertIn("RAM — · GPU 메모리 —", inspector.memory_label.text())
