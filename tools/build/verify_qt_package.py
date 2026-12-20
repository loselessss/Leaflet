"""Verify the Qt 6 runtime and isolated workers in a Windows distribution."""
from pathlib import Path
import argparse
import json
import subprocess
import tempfile

from PyInstaller.archive.readers import CArchiveReader
import pymupdf


def verify(root):
    app = root.resolve() / "Leaflet"
    editor = app / "leaflet-editor.exe"
    ocr = app.parent / "Leaflet-ocr/leaflet-ocr.exe"
    for required in (app / "Leaflet.exe", app / "Qt6Widgets.dll", app / "platforms/qwindows.dll",
                     editor, ocr, ocr.parent / "_internal/rapidocr/models/korean_PP-OCRv5_rec_mobile.onnx"):
        if not required.is_file():
            raise FileNotFoundError(required)
    for folder in (app, ocr.parent):
        for path in folder.rglob("*"):
            if path.name.lower().startswith(("pyqt", "qt5", "pyside")):
                raise ValueError(f"Unexpected GUI dependency: {path}")
    for worker in (editor, ocr):
        archive = CArchiveReader(str(worker))
        for entry in archive.toc:
            if entry.endswith(".pyz"):
                for module in archive.open_embedded_archive(entry).toc:
                    if module.lower().startswith(("pyqt", "pyside", "pdfeditor.legacy_app")):
                        raise ValueError(f"{worker.name}: unexpected module {module}")

    with tempfile.TemporaryDirectory() as work:
        def request(worker, data):
            result = subprocess.run([str(worker)], cwd=work, capture_output=True, timeout=120,
                                    input=json.dumps(data).encode() + b"\n")
            if result.returncode:
                raise RuntimeError((result.stdout + result.stderr)[-2000:].decode(errors="replace"))
            return [json.loads(line) for line in result.stdout.splitlines() if line.startswith(b"{")]

        source = Path(work) / "scan.pdf"
        output = source.with_name("recognized.pdf")
        with pymupdf.open() as text_doc, pymupdf.open() as scan:
            page = text_doc.new_page(width=480, height=160)
            page.insert_text((40, 80), "LEAFLET 12345", fontsize=42)
            image = page.get_pixmap(matrix=pymupdf.Matrix(2, 2))
            scan.new_page(width=480, height=160).insert_image(page.rect, pixmap=image)
            scan.save(source)
        events = request(ocr, dict(path=str(source), pages=[0]))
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
    print("Qt 6 package and OCR round trip verified")
