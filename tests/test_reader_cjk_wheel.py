"""Exercise cold reader startup and rapid page transitions in isolated Qt processes."""
import importlib.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

SAMPLES = {
    "korea": "철학 강의 인간의 본성과 도덕적 판단에 대하여",
    "china-s": "哲学讲义 关于人性与道德判断的研究",
    "china-t": "哲學講義 關於人性與道德判斷的研究",
}


@unittest.skipUnless(importlib.util.find_spec("PyQt5") is not None, "PyQt5 is required")
class ReaderWheelTests(unittest.TestCase):
    def test_cold_start_wheel(self):
        for font in SAMPLES:
            with self.subTest(font=font), tempfile.TemporaryDirectory() as folder:
                env = dict(os.environ, USERPROFILE=folder, HOME=folder,
                           PYTHONUTF8="1", LEAFLET_RENDER_BACKEND="gpu")
                env["QT_QPA_PLATFORM"] = "windows" if os.name == "nt" else "offscreen"
                result = subprocess.run(
                    [sys.executable, "-X", "faulthandler", "-m", "tests.test_reader_cjk_wheel",
                     font, folder], cwd=Path(__file__).resolve().parents[1],
                    env=env, capture_output=True, encoding="utf8", errors="replace", timeout=120)
                log = (result.stdout + result.stderr)[-2500:]
                self.assertEqual(result.returncode, 0, log)
                self.assertIn("wheel complete", result.stdout, log)
                if font == "korea":
                    self.assertIn("zoom 100-3200-100 complete", result.stdout, log)
                print(result.stdout.strip(), flush=True)


def exercise(font, folder):
    import pymupdf
    from PyQt5.QtCore import QPoint, QPointF, Qt, QTimer
    from PyQt5.QtGui import QWheelEvent
    from PyQt5.QtWidgets import QApplication
    from pdfeditor import settings
    from pdfeditor.legacy_app import new_window

    settings.PATH = str(folder / "settings.json")
    settings._OLD_PATH = str(folder / "old.json")
    path = folder / (SAMPLES[font][:4] + ".pdf")
    with pymupdf.open() as doc:
        for n in range(32):
            page = doc.new_page()
            page.insert_text((36, 60), (SAMPLES[font] + f" {n+1}\n") * 32,
                             fontname=font, fontsize=14)
            # Ensure the first two pages exercise adaptive GPU zoom timing.
            if n < 2:
                shape = page.new_shape()
                for i in range(600):
                    x, y = 36 + i % 60 * 8, 740 + i // 60 * 6
                    shape.draw_rect((x, y, x + 3, y + 3))
                    shape.finish(color=None, fill=(0.25, 0.35, 0.5))
                shape.commit()
        doc.save(path, deflate=True)
    QApplication.setAttribute(Qt.AA_ShareOpenGLContexts)
    app = QApplication([])
    app.setQuitOnLastWindowClosed(False)
    app.setWheelScrollLines(3)
    window = new_window(workspace_mode="reader", standalone=True)
    window.move(-8000, -8000)
    window.resize(900, 680)
    tab = window.open_in_tab(str(path))

    def scroll():
        if tab.view.verticalScrollBar().maximum() <= 0:
            QTimer.singleShot(10, scroll)
            return
        if tab.page_index != 0:
            raise AssertionError("expected page 1 at startup")
        wheel(0)

    def wheel(step):
        if tab.page_index == 1:
            QTimer.singleShot(1500, finish)
            return
        if step >= 60 or tab.page_index > 1:
            raise AssertionError(f"missed page 2, ended at {tab.page_index + 1}")
        viewport = tab.view.viewport()
        pos = viewport.rect().center()
        app.sendEvent(viewport, QWheelEvent(
            QPointF(pos), QPointF(viewport.mapToGlobal(pos)), QPoint(), QPoint(0, -120),
            Qt.NoButton, Qt.NoModifier, Qt.NoScrollPhase, False))
        QTimer.singleShot(8, lambda: wheel(step + 1))

    def finish():
        if not window.isVisible() or tab.page_index != 1:
            raise AssertionError("reader did not stay open on page 2")
        print(font, "page 2", tab.view.render_diagnostic(1), flush=True)
        if font == "korea":
            QTimer.singleShot(0, zoom_step)
        else:
            close()

    # Match the toolbar multiplier and include the reported crash threshold.
    levels = [100.0]
    while levels[-1] < 3200:
        levels.append(min(3200.0, levels[-1] * 1.25))
    levels = sorted(levels + [300.0])
    levels += levels[-2::-1]

    def zoom_step():
        if not levels:
            print("zoom 100-3200-100 complete", flush=True)
            close()
            return
        target = levels.pop(0)
        tab.set_zoom_percent(target)
        QTimer.singleShot(500, lambda: verify_zoom(target))

    def verify_zoom(target):
        if not window.isVisible() or abs(tab.zoom_percent() - target) > 0.01:
            raise AssertionError(f"failed zoom at {target}%")
        zoom_step()

    def close():
        window.close()
        window.deleteLater()
        QTimer.singleShot(100, app.quit)

    QTimer.singleShot(0, scroll)
    QTimer.singleShot(105000, lambda: app.exit(2))
    if app.exec_() != 0:
        raise AssertionError("reader startup or navigation timed out")
    print("wheel complete", flush=True)


if __name__ == "__main__":
    exercise(sys.argv[1], Path(sys.argv[2]))
