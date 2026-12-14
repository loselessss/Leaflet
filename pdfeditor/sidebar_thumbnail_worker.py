"""Render reader previews and sidebar thumbnails in the headless PDF worker."""
from concurrent.futures import ThreadPoolExecutor
from io import BytesIO
import os
from tempfile import TemporaryDirectory

from .raster_pool import pool, LIMIT, _LABELS
from .dev_trace import worker_start, worker_finish

THUMBNAIL_WORKERS = min(4, LIMIT)
_executor = ThreadPoolExecutor(max_workers=THUMBNAIL_WORKERS, thread_name_prefix="leaflet-sidebar-thumb")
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
        return cached_thumbnail(identity, page, zoom, lambda: _rasterize(path, page, zoom),
                                "thumbnail", preview=True)


def cached_thumbnail(identity, page, zoom, render, role, *, preview=False):
    from .settings import disk_cache_mb
    if not disk_cache_mb():
        return render()
    from PIL import Image
    from pymupdf import VersionBind
    from . import scene_disk_cache as cache

    key = cache.thumbnail_key(*identity, (VersionBind, page, zoom) if preview else
                              ("sidebar-rgb-v1", VersionBind, page, zoom))
    load = cache.load_reader_preview
    save = cache.save_reader_preview
    token = worker_start("CPU Worker", f"{_LABELS[role]} · 캐시 · p.{page + 1}")
    try:
        png = load(key)
        if png:
            try:
                with Image.open(BytesIO(png), formats=["PNG"]) as image:
                    w, h = image.size
                    if image.mode == "RGB" and w * h * 3 <= _MAX_PAGE_BYTES:
                        return w, h, w * 3, image.tobytes()
            except (OSError, ValueError, Image.DecompressionBombError):
                pass
    finally:
        worker_finish(token)
    width, height, stride, pixels = render()
    if disk_cache_mb():
        with BytesIO() as encoded:
            image = Image.frombytes("RGB", (width, height), pixels)
            image.save(encoded, format="PNG", compress_level=1)
            save(key, encoded.getvalue())
    return width, height, stride, pixels


def _rasterize(path, page, zoom, *, password=None):
    owner = object()
    job = dict(path=os.path.abspath(path), password=password, max_page_bytes=_MAX_PAGE_BYTES)
    try:
        info, pixels = pool.render(owner, "thumbnail", job,
                                   dict(page=page, zoom=zoom, display_list=False))
        return info["width"], info["height"], info["width"] * 3, pixels
    finally:
        pool.release(owner)
