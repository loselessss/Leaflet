"""Interactive preview of the vector spans supported by the DX12 experiment."""
from concurrent.futures import ThreadPoolExecutor
import ctypes
from dataclasses import dataclass
import math
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

from PyQt5.QtCore import Qt, QTimer
from PyQt5.QtGui import QImage, QPixmap
from PyQt5.QtWidgets import QApplication, QComboBox, QLabel, QVBoxLayout, QWidget

from pdfeditor.paths import gpu_scene_worker_command
from pdfeditor.scene_worker_result import load
from tools.dx12_scene import Timing, build_inputs, load_dx12, unpack_scene

ROOT = Path(__file__).resolve().parents[1]
TARGET = ROOT / ".test-runtime/dx12-experiment/target"
DLL = TARGET / "release/leaflet_dx12_experiment.dll"
PDF = ROOT / "test/GPU renderer/Poster_ACB2015 인쇄용.pdf"
SPANS = ((4596, 5377), (36898, 37047))
ICC_DUPLICATE_WARNING = b"warning: found duplicate fz_icc_link in the store"
MAX_ZOOM = 3


def ensure_dx12():
    if not DLL.is_file():
        subprocess.run(["cargo", "build", "--release", "--locked", "--manifest-path",
                        str(ROOT / "native/dx12_experiment/Cargo.toml"),
                        "--target-dir", str(TARGET)], check=True)


def extract_page():
    with TemporaryDirectory() as directory:
        scene = Path(directory) / "page.scene"
        # Both selected spans are vector-only. Extract their paths without
        # preparing the rest of the page's raster resources at a higher scale.
        command = [*gpu_scene_worker_command(), str(PDF), str(scene), "--page", "0",
                   "--scale", "1", "--timeout", "60"]
        try:
            result = subprocess.run(command, stderr=subprocess.PIPE, check=True, timeout=70)
        except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as error:
            if error.stderr:
                print(error.stderr.decode(errors="replace").rstrip(), file=sys.stderr)
            raise RuntimeError("ACB2015 페이지 준비에 실패했습니다.") from error
        page = None
        try:
            with scene.open("rb") as stream:
                page = load(stream)
        finally:
            for line in result.stderr.splitlines():
                if page is None or not page.supported or line.strip() != ICC_DUPLICATE_WARNING:
                    print(line.decode(errors="replace"), file=sys.stderr)
    if not page.supported:
        raise RuntimeError(page.reason)
    return unpack_scene(page.compiled_packet)


def prepare_region(resources, commands, span):
    first, last = span
    payload, _, _ = build_inputs(None, resources, commands, first, last)
    boxes = [c.bounds for c in commands[first:last] if c.kind == 0 and c.bounds]
    bounds = (min(b[0] for b in boxes), min(b[1] for b in boxes),
              max(b[2] for b in boxes), max(b[3] for b in boxes))
    return payload, bounds


def prepare():
    ensure_dx12()
    resources, commands = extract_page()
    return [prepare_region(resources, commands, span) for span in SPANS]


def frame_geometry(bounds, zoom):
    left, top, right, bottom = bounds
    x = math.floor(left * zoom) - 8
    y = math.floor(top * zoom) - 8
    width = math.ceil(right * zoom) - x + 8
    height = math.ceil(bottom * zoom) - y + 8
    return x / zoom, y / zoom, width, height


@dataclass
class PreviewRenderer:
    library: ctypes.CDLL
    handle: int
    adapter: str
    stride: int
    pixels: ctypes.Array

    @classmethod
    def open(cls, payload, bounds):
        _, _, width, height = frame_geometry(bounds, MAX_ZOOM)
        stride = width * 4
        pixels = ctypes.create_string_buffer(stride * height)
        library, handle, adapter, _ = load_dx12(DLL, payload, width, height)
        return cls(library, handle, adapter, stride, pixels)

    def draw(self, zoom, left, top, width, height):
        timing = Timing()
        if self.library.leaflet_dx12_render(self.handle, zoom, left, top, 0xffffffff, 3,
                                            self.pixels, len(self.pixels), ctypes.byref(timing)):
            raise RuntimeError("DX12 렌더링에 실패했습니다.")
        # The backing buffer uses the largest zoom's stride. Display just the
        # requested pixel rectangle without resizing the image.
        return QImage(self.pixels.raw, width, height, self.stride, QImage.Format_ARGB32).copy()

    def close(self):
        self.library.leaflet_dx12_close(self.handle)


class Viewer(QWidget):
    def __init__(self):
        super().__init__()
        self.regions = []
        self.renderers = {}
        self.setWindowTitle("Leaflet · ACB2015 DX12 실험")
        layout = QVBoxLayout(self)
        self.region = QComboBox()
        self.region.addItems([f"구간 {i} · 명령 {first}–{last - 1}"
                              for i, (first, last) in enumerate(SPANS, 1)])
        self.zoom = QComboBox()
        self.zoom.addItems(["100%", "200%", "300%"])
        self.zoom.setCurrentIndex(2)
        self.preview = QLabel()
        self.preview.setAlignment(Qt.AlignCenter)
        self.status = QLabel("ACB2015 페이지 준비 중…")
        self.status.setWordWrap(True)
        for widget in (self.region, self.zoom, self.preview, self.status):
            layout.addWidget(widget)
        self.region.setEnabled(False)
        self.zoom.setEnabled(False)
        self.region.currentIndexChanged.connect(self.redraw)
        self.zoom.currentIndexChanged.connect(self.redraw)
        self.resize(640, 380)

    def page_ready(self, preparation):
        try:
            self.regions = preparation.result()
        except Exception as error:
            self.show_error(error)
            return
        self.region.setEnabled(True)
        self.zoom.setEnabled(True)
        self.redraw()

    def redraw(self):
        try:
            self.render()
        except (OSError, RuntimeError) as error:
            self.preview.clear()
            self.show_error(error)

    def show_error(self, error):
        self.status.setText(str(error))
        print(error, file=sys.stderr)

    def render(self):
        index = self.region.currentIndex()
        payload, bounds = self.regions[index]
        zoom = self.zoom.currentIndex() + 1
        left, top, width, height = frame_geometry(bounds, zoom)
        renderer = self.renderers.get(index)
        if renderer is None:
            renderer = self.renderers[index] = PreviewRenderer.open(payload, bounds)
        frame = renderer.draw(zoom, left, top, width, height)
        self.preview.setPixmap(QPixmap.fromImage(frame))
        self.status.setText(f"{renderer.adapter} · {width} × {height} px")

    def release_renderers(self):
        for renderer in self.renderers.values():
            renderer.close()
        self.renderers.clear()


def main():
    app = QApplication(sys.argv)
    viewer = Viewer()
    with ThreadPoolExecutor(max_workers=1) as executor:
        preparation = executor.submit(prepare)
        timer = QTimer(viewer)

        def update_viewer():
            if preparation.done():
                timer.stop()
                viewer.page_ready(preparation)

        timer.timeout.connect(update_viewer)
        viewer.show()
        timer.start(50)
        try:
            return app.exec_()
        finally:
            viewer.release_renderers()
