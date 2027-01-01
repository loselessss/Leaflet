import importlib.util
import os
import unittest

from pdfeditor.ui_policy import Lane, UiPolicy


class UiPolicyTests(unittest.TestCase):
    def test_input_defers_new_thumbnails_and_preserves_order(self):
        q = UiPolicy()
        q.post("sidebar", Lane.SIDEBAR, 0)
        q.post("organizer", Lane.ORGANIZER, 0)
        q.interaction(0)
        q.post("reader", Lane.SHARP, .01)
        q.post("reader", Lane.DISPLAY, .01)
        self.assertEqual(q.take(.02)[0], ("reader", Lane.DISPLAY))
        self.assertEqual(q.take(.02)[0], ("reader", Lane.SHARP))
        self.assertEqual(q.take(.02), (None, .09))
        self.assertEqual(q.take(.1)[0], ("sidebar", Lane.SIDEBAR))
        self.assertEqual(q.take(.1)[0], ("organizer", Lane.ORGANIZER))

    def test_continuous_input_does_not_starve_previous_page(self):
        q = UiPolicy()
        q.post("old", Lane.ORGANIZER, 0)
        for i in range(1, 6):
            q.interaction(i * .05)
            q.post("old", Lane.ORGANIZER, i * .05)
        q.post("current", Lane.DISPLAY, .25)
        self.assertEqual(q.take(.25)[0], ("old", Lane.ORGANIZER))
        self.assertEqual(q.take(.25)[0], ("current", Lane.DISPLAY))
        self.assertEqual(q.take(.25), (None, None))

    def test_zoom_burst_prioritizes_latest_view_and_defers_background(self):
        q = UiPolicy()
        for lane in (Lane.PREFETCH, Lane.SIDEBAR, Lane.ORGANIZER):
            q.post("background", lane, 0)
        for i in range(10):
            q.zoom(i * .05)
            q.post("reader", Lane.SHARP, i * .05)
        self.assertEqual(q.take(.46)[0], ("reader", Lane.SHARP))
        self.assertEqual(q.take(.46), (None, .54))
        self.assertEqual([q.take(.55)[0][1] for _ in range(3)],
                         [Lane.SIDEBAR, Lane.ORGANIZER, Lane.PREFETCH])

    @unittest.skipUnless(importlib.util.find_spec("PyQt5") is not None, "PyQt5 is required")
    def test_bridge_coalesces_and_skips_deleted_widget(self):
        os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
        from PyQt5.QtWidgets import QApplication, QWidget
        from PyQt5.QtTest import QTest
        from PyQt5 import sip
        from pdfeditor.ui_orchestrator import orchestrator
        app = QApplication.instance() or QApplication([])
        events = []

        class Widget(QWidget):
            def record(self):
                events.append(self.objectName())

        first, second = Widget(), Widget()
        first.setObjectName("first")
        bridge = orchestrator()
        self.assertIs(orchestrator(), bridge)
        bridge.post(first.record, Lane.DISPLAY)
        bridge.post(first.record, Lane.DISPLAY)
        bridge.post(second.record, Lane.DISPLAY)
        bridge.post(first.record, Lane.PREFETCH)
        bridge.cancel(first.record, Lane.PREFETCH)
        sip.delete(second)
        QTest.qWait(20)
        self.assertEqual(events, ["first"])
        first.close()
