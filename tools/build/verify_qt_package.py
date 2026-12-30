"""Verify the pure-native Qt 6 runtime and isolated workers in a Windows distribution."""
import argparse
import json
from pathlib import Path
import re
import subprocess
import tempfile

import pymupdf

REQUIRED_FILES = (
    "Leaflet.exe",
    "leaflet-editor.exe",
    "mupdfcpp64.dll",
    "Qt6Widgets.dll",
    "platforms/qwindows.dll",
    "ocr/leaflet-ocr.exe",
    "ocr/onnxruntime.dll",
    "ocr/models/PP-OCRv6_det_small.onnx",
    "ocr/models/ch_ppocr_mobile_v2.0_cls_mobile.onnx",
    "ocr/models/korean_PP-OCRv5_rec_mobile.onnx",
    "_internal/native/spdf_d2d_renderer.dll",
    "_internal/native/leaflet_mupdf_path.dll",
    "_internal/native/leaflet_pdf_thumbnail.dll",
    "_internal/native/leaflet-gpu-scene-worker.exe",
    "_internal/native/rhwp.exe",
)
FORBIDDEN_PREFIXES = ("pyqt", "qt5", "pyside", "cv2", "libscipy_openblas")
FORBIDDEN_REGEX = re.compile(r"^python3\d*\.dll$|\.pdb$", re.IGNORECASE)


def verify(root):
    app = root.resolve() / "Leaflet"
    editor = app / "leaflet-editor.exe"
    ocr = app / "ocr" / "leaflet-ocr.exe"
    for rel in REQUIRED_FILES:
        required = app / rel
        if not required.is_file():
            raise FileNotFoundError(required)
    if (app / "ocr" / "mupdfcpp64.dll").exists():
        raise ValueError("Duplicate ocr/mupdfcpp64.dll found; ocr worker must share ../mupdfcpp64.dll")
    if (app / "ocr" / "Qt6Core.dll").exists():
        raise ValueError("Duplicate ocr/Qt6Core.dll found; ocr worker must share ../Qt6Core.dll")
    for path in app.rglob("*"):
        if not path.is_file():
            continue
        low = path.name.lower()
        if low.startswith(FORBIDDEN_PREFIXES) or FORBIDDEN_REGEX.search(low):
            raise ValueError(f"Unexpected bundled dependency: {path}")

    with tempfile.TemporaryDirectory() as work:
        def request(worker, data):
            result = subprocess.run([str(worker)], cwd=work, capture_output=True, timeout=120,
                                    input=json.dumps(data).encode("utf-8") + b"\n")
            if result.returncode:
                raise RuntimeError((result.stdout + result.stderr)[-2000:].decode(errors="replace"))
            return [json.loads(line) for line in result.stdout.splitlines() if line.startswith(b"{")]

        source = Path(work) / "scan.pdf"
        output = source.with_name("recognized.pdf")
        with pymupdf.open() as text_doc, pymupdf.open() as scan:
            page = text_doc.new_page(width=480, height=160)
            page.insert_text((40, 80), "LEAFLET 12345", fontsize=42)
            image = page.get_pixmap(matrix=pymupdf.Matrix(2, 2), alpha=False)
            scan.new_page(width=480, height=160).insert_image(page.rect, pixmap=image)
            scan.save(source)
        events = request(ocr, dict(path=str(source), pages=[0], engine="rapidocr"))
        items = next(event["items"] for event in events if event["type"] == "page")
        request(editor, dict(source=str(source), output=str(output),
                             operations=[dict(page=0, action="ocr", items=items)]))
        with pymupdf.open(output) as document:
            text = "".join(document[0].get_text().split())
            if text != "LEAFLET12345":
                raise ValueError(f"Unexpected OCR text: {text!r}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path, nargs="?", default=Path("dist"))
    verify(parser.parse_args().root)
    print("Pure-native Qt 6 package and OCR round trip verified")
