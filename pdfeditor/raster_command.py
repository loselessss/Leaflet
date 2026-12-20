"""Launch the shared CPU raster worker for a specific client."""
from pathlib import Path
import sys


def renderer_command(role, slot=None):
    if role not in ("reader", "thumbnail", "ocr", "pool"):
        raise ValueError("Unknown raster role")
    if getattr(sys, "frozen", False):
        exe = Path(sys.executable)
        if role == "ocr":
            root = exe.resolve().parent.parent
            exe = next((p for p in (root / "leaflet-editor.exe", root / "Leaflet" / "leaflet-editor.exe")
                        if p.is_file()), None)
            if exe is None:
                raise FileNotFoundError("Leaflet PDF raster worker is missing")
        command = [str(exe), "--pdf-raster-worker"]
    else:
        command = [sys.executable, "-m", "pdfeditor.pdf_raster_worker"]
    command.append(f"--raster-role={role}")
    if slot is not None:
        command.append(f"--raster-slot={int(slot)}")
    return command
