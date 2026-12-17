import os
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path

from PyQt5.QtCore import QEvent, QTranslator
from PyQt5.QtWidgets import QApplication, QDialogButtonBox, QLineEdit, QPushButton, QWidget

from pdfeditor import i18n
from pdfeditor.application_events import application_events


class TranslationLifecycleTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
        cls.app = QApplication.instance() or QApplication([])

    def setUp(self):
        self.addCleanup(i18n.set_language, i18n.language())
        self.catalog = i18n.install(self.app, "en")

    def test_catalogs_match_sources(self):
        for code in i18n.SUPPORTED_LANGUAGES:
            catalog = i18n._catalog(code)
            self.assertIsInstance(catalog, QTranslator)
            path = Path(i18n.__file__).with_name("catalogs") / f"leaflet_{code}.ts"
            for context in ET.parse(path).findall("context"):
                name = context.findtext("name")
                for message in context.findall("message"):
                    key = message.findtext("source").encode("utf-8")
                    self.assertEqual(catalog.translate(name, key),
                                     message.findtext("translation"), (name, key))

    def test_no_widget_walk_or_user_text_rewrite(self):
        class Window(QWidget):
            def findChildren(self, *args, **kwargs):
                raise AssertionError("Unexpected widget walk")

        window = Window()
        editor = QLineEdit("저장", window)
        label = QPushButton(i18n.tr("저장"), window)
        events = application_events(self.app)
        for kind in (QEvent.ChildAdded, QEvent.Polish, QEvent.Show):
            events.eventFilter(window, QEvent(kind))
        self.app.processEvents()
        self.assertEqual(editor.text(), "저장")
        self.assertEqual(label.text(), "Save")
        self.assertFalse(hasattr(self.app, "_spdf_translate_tree"))

    def test_native_buttons_and_repeated_install(self):
        self.assertIs(self.catalog, i18n.install(self.app, "en"))
        for code, expected in (("ko", "저장"), ("en", "Save")):
            i18n.set_language(code)
            box = QDialogButtonBox(QDialogButtonBox.Save)
            self.assertEqual(box.button(QDialogButtonBox.Save).text(), expected)
