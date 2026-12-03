"""Render sidebar thumbnails with the isolated, headless PDF raster worker."""
from concurrent.futures import ThreadPoolExecutor
import json
import os
import subprocess
import sys
from tempfile import TemporaryDirectory

from .ocr_page_source import renderer_command
from .paths import is_frozen

_executor = ThreadPoolExecutor(max_workers=1, thread_name_prefix="leaflet-sidebar-thumb")
_MAX_PAGE_BYTES = 16 * 1024 * 1024


def submit(document, page, zoom):
    directory = TemporaryDirectory(prefix="leaflet-sidebar-thumb-")
    path = os.path.join(directory.name, "document.pdf")
    try:
        if document.link_immutable_snapshot(path):
            future = _executor.submit(_render, directory, path, page, zoom)

            def clean_cancelled(job):
                if job.cancelled():
                    directory.cleanup()

            future.add_done_callback(clean_cancelled)
            return future
    except BaseException:
        directory.cleanup()
        raise
    directory.cleanup()
    return None


def _render(directory, path, page, zoom):
    with directory:
        command = [sys.executable, "--ocr-render-worker"] if is_frozen() else renderer_command()
        job = dict(path=path, zoom=zoom, max_page_bytes=_MAX_PAGE_BYTES)
        request = (json.dumps(job) + "\n" + json.dumps(dict(page=page)) + "\n").encode()
        result = subprocess.run(command, input=request, stdout=subprocess.PIPE,
                                stderr=subprocess.DEVNULL, timeout=20, check=True,
                                env=dict(os.environ, PYINSTALLER_RESET_ENVIRONMENT="1"),
                                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        header, separator, pixels = result.stdout.partition(b"\n")
        if not separator or len(header) > 4096:
            raise ValueError("Invalid sidebar thumbnail header")
        info = json.loads(header)
        width, height = info["width"], info["height"]
        if (width <= 0 or height <= 0 or
                len(pixels) != width * height * 3 or len(pixels) > _MAX_PAGE_BYTES):
            raise ValueError("Invalid sidebar thumbnail size")
        return width, height, width * 3, pixels
