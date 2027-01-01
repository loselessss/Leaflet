import importlib.util
import os
import sys
import unittest
from unittest.mock import patch

from pdfeditor.dev_profile_process import RECORD, ROOT, aggregate, register_symbols


class RecorderTests(unittest.TestCase):
    def test_ring_wrap_and_exclusive_times(self):
        buf = bytearray(4 * RECORD.size)
        entries = [(2, 10, 1), (3, 15, 2), (0, 30, 5), (0, 50, 7)]
        for index, row in enumerate(entries, 3):
            RECORD.pack_into(buf, index % 4 * RECORD.size, *row)
        symbols = {}
        register_symbols(symbols, [(2, 'app.py', 'outer', 7), (3, 'app.py', 'inner', 9)])
        calls, rows = aggregate(buf, 3, 7, symbols)
        self.assertEqual(len(rows), 2)
        self.assertEqual(calls[0].path, ('outer  (app.py:7)', 'inner  (app.py:9)'))
        self.assertEqual(sum(c.own_cpu for c in calls), 6)
        self.assertEqual(sum(c.own_wall for c in calls), 40)

    @unittest.skipUnless(sys.platform == 'win32', 'Windows native recorder')
    def test_symbol_names_and_backpressure(self):
        from pdfeditor._path_packer import ProfileRecorder, ReaderLayout, reader_vector_scale
        layout = ReaderLayout([], 1.)
        buf = bytearray(4 * RECORD.size)
        recorder = ProfileRecorder(buf, str(ROOT))
        previous = sys.getprofile()
        try:
            sys.setprofile(recorder)
            reader_vector_scale(2., 1., 64.)
            layout.geometry()
            layout.geometry()
        finally:
            sys.setprofile(previous)
        first, end, lost, metadata = recorder.publish()
        self.assertEqual((first, end, lost), (0, 4, 2))
        symbols = {}
        register_symbols(symbols, metadata)
        calls, rows = aggregate(buf, first, end, symbols)
        self.assertEqual(set(rows), {'Rust  reader_vector_scale', 'Rust  ReaderLayout.geometry'})
        recorder.acknowledge(end)
        try:
            sys.setprofile(recorder)
            layout.geometry()
        finally:
            sys.setprofile(previous)
        self.assertEqual(recorder.publish(), (4, 6, 0, []))

    @unittest.skipUnless(importlib.util.find_spec("PyQt5") is not None, "PyQt5 is required")
    def test_reset_pause_and_resume(self):
        from PyQt5.QtWidgets import QApplication
        from pdfeditor.dev_profile_process import RemoteInspector
        app = QApplication.instance() or QApplication([])
        with patch("builtins.print") as send:
            inspector = RemoteInspector(bytearray(96))
            inspector.toggle_capture()
            self.assertFalse(inspector.running)
            inspector.reset_capture()
            self.assertEqual(inspector.epoch, 1)
            inspector.toggle_capture()
            self.assertTrue(inspector.running)
            self.assertEqual([x.args[0] for x in send.call_args_list], ["start", "pause", "reset", "start"])
            inspector.deleteLater()
            app.processEvents()
