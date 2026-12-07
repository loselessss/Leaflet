"""Render reader previews and sidebar thumbnails in the headless PDF worker."""
from concurrent.futures import ThreadPoolExecutor
import json
from io import BytesIO
import os
import subprocess
import sys
from tempfile import TemporaryDirectory

from .ocr_page_source import renderer_command
from .paths import is_frozen

_executor = ThreadPoolExecutor(max_workers=1, thread_name_prefix="leaflet-sidebar-thumb")
_MAX_PAGE_BYTES = 16 * 1024 * 1024


def submit(document, page, zoom, *, cache_reader_preview=False, allow_snapshot_export=False):
    directory = TemporaryDirectory(prefix="leaflet-sidebar-thumb-", ignore_cleanup_errors=True)
    path = os.path.join(directory.name, "document.pdf")
    try:
        immutable = document.link_immutable_snapshot(path)
        if immutable or allow_snapshot_export:
            password = None if immutable else document.write_raster_snapshot(path)
            revision = getattr(document, "_source_revision", None) if immutable else None
            identity = ((document.path, tuple(revision))
                        if cache_reader_preview and revision and document.disk_render_cache else None)
            future = _executor.submit(_render, directory, path, page, zoom, identity, password)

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


def _render(directory, path, page, zoom, identity, password=None):
    with directory:
        if identity is None:
            return _rasterize(path, page, zoom, password=password)
        from .settings import disk_cache_mb
        if not disk_cache_mb():
            return _rasterize(path, page, zoom)

        from PIL import Image
        from pymupdf import VersionBind
        from . import scene_disk_cache as cache

        path_key, revision = identity
        cache_key = cache.thumbnail_key(path_key, revision, (VersionBind, page, zoom))
        png = cache.load_reader_preview(cache_key)
        if png is not None:
            try:
                with Image.open(BytesIO(png), formats=["PNG"]) as image:
                    width, height = image.size
                    if image.mode == "RGB" and width * height * 3 <= _MAX_PAGE_BYTES:
                        return width, height, width * 3, image.tobytes()
            except (OSError, ValueError, Image.DecompressionBombError):
                pass
        width, height, stride, pixels = _rasterize(path, page, zoom)
        if disk_cache_mb():
            with BytesIO() as encoded:
                image = Image.frombytes("RGB", (width, height), pixels)
                image.save(encoded, format="PNG", compress_level=1)
                cache.save_reader_preview(cache_key, encoded.getvalue())
        return width, height, stride, pixels


def _rasterize(path, page, zoom, *, password=None):
    command = [sys.executable, "--ocr-render-worker"] if is_frozen() else renderer_command()
    job = dict(path=path, password=password, max_page_bytes=_MAX_PAGE_BYTES)
    request = (json.dumps(job) + "\n" + json.dumps(dict(page=page, zoom=zoom)) + "\n").encode()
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
