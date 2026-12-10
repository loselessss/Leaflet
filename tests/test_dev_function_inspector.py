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

    def test_logical_module_classification_splits_renderer_and_pipeline_roles(self):
        from pdfeditor.dev_function_inspector import classify_logical_module

        self.assertEqual(classify_logical_module("rust_scene_compiler", "compile_vector_page"), "Parser")
        self.assertEqual(classify_logical_module("reader_widget", "paintEvent"), "CPU Orchestrator")
        self.assertEqual(classify_logical_module("d2d_backend", "create_rust_scene"), "GPU Upload")
        self.assertEqual(classify_logical_module("gpu_scene_stage", "_transfer"), "GPU Upload")
        self.assertEqual(classify_logical_module("d2d_backend", "draw_scene"), "GPU Worker")
        self.assertEqual(classify_logical_module("document_night", "apply"), "GPU Worker")
        self.assertEqual(classify_logical_module("d2d_backend", "end_frame"), "Present")
        self.assertEqual(classify_logical_module("d2d_backend", "request_sharp_scene"), "CPU Orchestrator")
        self.assertEqual(classify_logical_module("editing", "commit"), "Editor")
        self.assertEqual(classify_logical_module("app", "_open_tab"), "UI / App")
        self.assertEqual(
            classify_logical_module(None, None, is_c_call=True, qualname="reader_paint_d2d"),
            "CPU Orchestrator",
        )
        self.assertEqual(
            classify_logical_module(None, None, is_c_call=True, qualname="compile_scene"),
            "Parser",
        )

    def test_module_tree_rolls_up_interior_nodes_and_formats_adaptive_units(self):
        from pdfeditor.dev_trace_view import TraceTree, format_count, format_duration_ns

        self.assertEqual(format_duration_ns(420), "420 ns")
        self.assertEqual(format_duration_ns(12_500), "12.5 µs")
        self.assertEqual(format_duration_ns(245_000), "245 µs")
        self.assertEqual(format_duration_ns(12_340_000), "12.34 ms")
        self.assertEqual(format_duration_ns(1_250_000_000), "1.25 s")
        self.assertEqual(format_count(14744), "14,744")

        tree = TraceTree(None, TraceTree.module_headers, Qt.DescendingOrder)
        self.addCleanup(tree.close)
        totals = {
            ("CPU Orchestrator", ("paintEvent  (reader_widget.py:350)", "draw_tile  (reader_widget.py:362)")): [
                3, 500_000, 1_500_000
            ],
            ("Parser", ("compile  (rust_scene_compiler.py:10)",)): [
                1, 200_000, 2_500_000
            ],
        }
        tree.show_modules(totals)
        top = {tree.topLevelItem(i).text(0): tree.topLevelItem(i) for i in range(tree.topLevelItemCount())}
        self.assertEqual(set(top), {"CPU Orchestrator", "Parser"})
        orch = top["CPU Orchestrator"]
        self.assertEqual(orch.text(1), "3")
        self.assertEqual(orch.text(2), "1.50 ms")
        self.assertEqual(orch.text(3), "—")
        self.assertEqual(orch.text(4), "500 µs")
        self.assertEqual(orch.text(5), "37.5%")
        mid = orch.child(0)
        self.assertEqual(mid.text(0), "paintEvent  (reader_widget.py:350)")
        self.assertEqual(mid.text(1), "3")
        self.assertEqual(mid.text(2), "1.50 ms")
        self.assertEqual(mid.text(3), "—")
        self.assertEqual(mid.text(4), "500 µs")
        self.assertEqual(mid.text(5), "37.5%")
        leaf = mid.child(0)
        self.assertEqual(leaf.text(0), "draw_tile  (reader_widget.py:362)")
        self.assertEqual(leaf.text(2), "1.50 ms")
        self.assertEqual(leaf.text(3), "1.50 ms")

    def test_worker_slots_and_present_host_timings_attach_to_logical_modules(self):
        from pdfeditor import dev_trace

        with patch.object(d2d_backend, "_frame_timings", {}):
            inspector = FunctionInspector(None)
            self.addCleanup(inspector.close)
            inspector.toggle_capture()  # pause automatic timer capture
            dev_trace.set_capture(True)
            self.addCleanup(dev_trace.set_capture, False)
            t0 = dev_trace.worker_start("CPU Worker #0", "장면 컴파일 · p.1")
            t1 = dev_trace.worker_start("CPU Worker #1", "프리페치 컴파일 · p.2")
            t2 = dev_trace.worker_start("GPU Upload", "스테이징 비트맵 업로드")
            dev_trace.worker_finish(t0)
            dev_trace.worker_finish(t2)
            # Keep t1 open so it shows up in pending worker diagnostics.
            inspector.profile.rows["d2d_backend.py:984  end_frame"] = (1, 12.0, 12.0, 12.0, 12.0)
            from pdfeditor.dev_trace_view import Call
            inspector.profile.calls.append(
                Call("Present", ("end_frame  (d2d_backend.py:984)",), 100, 12_000_100, 1_000_000, 1_000_000, 12_000_000)
            )
            d2d_backend._frame_timings["DX12 Frame Submit"] = (1, 3.0, 3.0, 3.0)
            d2d_backend._frame_timings["DXGI Present"] = (1, 5.0, 5.0, 5.0)
            inspector._sample_started = 0.0
            with patch.object(inspector, "_end_sample", return_value=0.1):
                inspector.refresh()
            dev_trace.worker_finish(t1)

            modules_tree = inspector.live_tab.widget(0)
            top = {
                modules_tree.topLevelItem(i).text(0): modules_tree.topLevelItem(i)
                for i in range(modules_tree.topLevelItemCount())
            }
            self.assertIn("CPU Worker #0", top)
            self.assertIn("CPU Worker #1", top)
            self.assertIn("GPU Upload", top)
            self.assertIn("Present", top)
            present = top["Present"]
            self.assertEqual(present.text(2), "12.00 ms")
            end_frame_item = present.child(0)
            self.assertEqual(end_frame_item.text(0), "end_frame  (d2d_backend.py:984)")
            self.assertEqual(end_frame_item.text(2), "12.00 ms")
            self.assertEqual(end_frame_item.text(3), "4.00 ms")
            children = {end_frame_item.child(i).text(0): end_frame_item.child(i) for i in range(end_frame_item.childCount())}
            self.assertEqual(set(children), {"DX12 Frame Submit", "DXGI Present"})

    def test_scene_service_expands_worker_lanes_without_double_counting(self):
        import tempfile
        from pathlib import Path
        from pdfeditor import dev_trace, native_scene_service

        dev_trace.set_capture(True)
        self.addCleanup(dev_trace.set_capture, False)
        dev_trace.drain()

        with tempfile.TemporaryDirectory() as directory:
            service = native_scene_service.SceneService.__new__(native_scene_service.SceneService)
            service.directory = Path(directory)
            service.lock = native_scene_service.threading.RLock()
            service.jobs = {}
            service._used_slots = set()
            service.idle_since = 0.0

            class _ProcessStub:
                def poll(self):
                    return 0

            service.process = _ProcessStub()
            job = native_scene_service.SceneServiceJob(service, "0-testjob", [], None)
            job.page_num = 1
            job.worker_slot = 0
            service._used_slots.add(0)
            service.jobs[job.identifier] = job
            job.trace_request = dev_trace.worker_start("CPU Worker #0", "장면 컴파일 · p.1")

            lanes_file = service.directory / (job.identifier + ".lanes")
            lanes_file.write_text(
                "0\tM\t1000\t4000\n"
                "1\tM\t1100\t4200\n"
                "2\tM\t1200\t4100\n"
                "3\tB\t4300\t5800\n",
                encoding="utf-8",
            )

            service._complete(job, 0)
            self.assertFalse(lanes_file.exists())

        events = dev_trace.drain()
        self.assertEqual(len(events), 4)
        self.assertEqual({ev[4] for ev in events}, {"CPU Worker #0", "CPU Worker #1", "CPU Worker #2", "CPU Worker #3"})
        self.assertTrue(all("장면 컴파일" not in ev[1] for ev in events))
        labels = {ev[4]: ev[1] for ev in events}
        self.assertEqual(labels["CPU Worker #0"], "장면 준비 · p.1")
        self.assertEqual(labels["CPU Worker #3"], "경로 경계 · p.1")
