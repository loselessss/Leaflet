import importlib.util
import unittest
from types import SimpleNamespace
from unittest.mock import Mock, patch


HAS_PYQT5 = importlib.util.find_spec("PyQt5") is not None


@unittest.skipUnless(HAS_PYQT5, "PyQt5가 설치된 환경에서 실행")
class WindowViewModeTests(unittest.TestCase):
    def test_child_input_goes_only_to_its_own_window(self):
        from PyQt5.QtCore import QEvent, Qt
        from PyQt5.QtGui import QKeyEvent
        from PyQt5.QtWidgets import QApplication, QWidget
        from pdfeditor.application_events import application_events

        app = QApplication.instance() or QApplication([])
        dispatcher = application_events(app)
        first, second = QWidget(), QWidget()
        child = QWidget(second)
        for window in (first, second):
            dispatcher.windows.add(window)
            window._handle_presentation_key = Mock(return_value=True)
            window._handle_document_drop = Mock(return_value=True)
        key = QKeyEvent(QEvent.KeyPress, Qt.Key_Right, Qt.NoModifier)
        self.assertTrue(app.sendEvent(child, key))
        drop = QEvent(QEvent.Drop)
        self.assertTrue(dispatcher.eventFilter(child, drop))
        second._handle_presentation_key.assert_called_once_with(key)
        second._handle_document_drop.assert_called_once_with(child, drop)
        first._handle_presentation_key.assert_not_called()
        first._handle_document_drop.assert_not_called()

    def test_presentation_arrow_keys_navigate_pages(self):
        from PyQt5.QtCore import QEvent, Qt
        from PyQt5.QtGui import QKeyEvent
        from pdfeditor.app import AppWindow

        tab = Mock()
        host = Mock(presentation_active=True, _presentation_tab=tab)
        right = QKeyEvent(QEvent.KeyPress, Qt.Key_Right, Qt.NoModifier)
        left = QKeyEvent(QEvent.KeyPress, Qt.Key_Left, Qt.NoModifier)

        self.assertTrue(AppWindow._handle_presentation_key(host, right))
        self.assertTrue(AppWindow._handle_presentation_key(host, left))
        tab.next_page.assert_called_once_with()
        tab.prev_page.assert_called_once_with()

    def test_modified_arrows_are_not_taken_by_presentation(self):
        from PyQt5.QtCore import QEvent, Qt
        from PyQt5.QtGui import QKeyEvent
        from pdfeditor.app import AppWindow

        tab = Mock()
        host = Mock(presentation_active=True, _presentation_tab=tab)
        event = QKeyEvent(QEvent.KeyPress, Qt.Key_Right, Qt.ControlModifier)

        self.assertFalse(AppWindow._handle_presentation_key(host, event))
        tab.next_page.assert_not_called()

    def test_tab_is_detached_before_slow_resources_are_released(self):
        from pdfeditor.app import AppWindow

        host = Mock()
        host._presentation_tab = None
        host._tabs.indexOf.return_value = 0
        host._tabs.count.return_value = 1
        host._dispose_removed_tab = AppWindow._dispose_removed_tab
        tab = Mock()
        tab._menubar = Mock()
        tab._ocr_worker = None

        with patch("pdfeditor.app.QTimer.singleShot") as single_shot:
            AppWindow._remove_tab(host, tab)

        tab.prepare_close_doc.assert_called_once_with()
        host._tabs.removeTab.assert_called_once_with(0)
        tab.hide.assert_called_once_with()
        tab.close_doc.assert_not_called()
        delay, cleanup = single_shot.call_args.args
        self.assertEqual(delay, 16)

        cleanup()
        tab.close_doc.assert_called_once_with()
        tab.deleteLater.assert_called_once_with()

    def test_running_ocr_cleanup_does_not_block_tab_close(self):
        from pdfeditor.app import AppWindow

        worker = Mock()
        worker.isRunning.return_value = True
        tab = Mock(_ocr_worker=worker)
        menubar = Mock()

        with patch("pdfeditor.app.QTimer.singleShot") as single_shot:
            AppWindow._dispose_removed_tab(tab, menubar)

        tab.close_doc.assert_not_called()
        worker.finished.connect.assert_called_once()
        delay, force_stop = single_shot.call_args.args
        self.assertEqual(delay, 2000)
        force_stop()
        worker.kill_process.assert_called_once_with()

    def test_full_screen_toggle_preserves_regular_chrome(self):
        from pdfeditor.app import AppWindow

        host = Mock()
        host.presentation_active = False
        host.isFullScreen.return_value = False
        AppWindow.toggle_full_screen(host)
        host.showFullScreen.assert_called_once_with()
        host.showNormal.assert_not_called()

        host.reset_mock()
        host.presentation_active = False
        host.isFullScreen.return_value = True
        AppWindow.toggle_full_screen(host)
        host.showNormal.assert_called_once_with()

    def test_presentation_hides_and_restores_window_chrome(self):
        from pdfeditor.app import AppWindow

        host = Mock()
        host.presentation_active = False
        host._presentation_tab = None
        host._presentation_window_state = None
        host.isFullScreen.return_value = False
        host.menuBar.return_value.isHidden.return_value = False
        host._tabs.tabBar.return_value.isHidden.return_value = False
        host._tabs.count.return_value = 0
        tab = Mock(doc=SimpleNamespace())

        with patch("pdfeditor.app.DocumentTab", type(tab)):
            AppWindow.toggle_presentation(host, tab)

        self.assertIs(host._presentation_tab, tab)
        tab.set_presentation_chrome_hidden.assert_called_once_with(True)
        host.menuBar.return_value.hide.assert_called_once_with()
        host._tabs.tabBar.return_value.hide.assert_called_once_with()
        host.showFullScreen.assert_called_once_with()

        host.presentation_active = True
        with patch("pdfeditor.app.DocumentTab", type(tab)):
            AppWindow.toggle_presentation(host, tab)

        self.assertIsNone(host._presentation_tab)
        tab.set_presentation_chrome_hidden.assert_called_with(False)
        host.showNormal.assert_called_once_with()


if __name__ == "__main__":
    unittest.main()
