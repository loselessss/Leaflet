"""Disposable scene and home-preview storage sharing one bounded SQLite cache."""

import base64
from dataclasses import fields, is_dataclass
import hashlib
import json
import os
from pathlib import Path
import sqlite3
import zlib

MAX_DECODED = 512 * 1024 * 1024
# Bump when extraction semantics or persisted fields change, not for UI releases.
SCENE_FORMAT_VERSION = 29
CACHE_SCHEMA_VERSION = 1
MAX_MAPPED_BYTES = 256 * 1024 * 1024
THUMBNAIL_ONLY_LIMIT = 16 * 1024 * 1024


def _limit():
    from .settings import disk_cache_mb
    return disk_cache_mb() * 1024 * 1024


def _storage_limit():
    return _limit() or THUMBNAIL_ONLY_LIMIT


def _oldest_scenes_sql(db):
    # Rust adds cost information when a compiled page is first persisted.
    if db.execute("SELECT 1 FROM sqlite_master WHERE type='view' AND name='scene_eviction'").fetchone():
        return "SELECT key,size FROM scene_eviction ORDER BY priority,key"
    return "SELECT key,length(data) FROM scenes ORDER BY used,key"


def _thumbnail_path_id(path):
    normalized = os.path.normcase(os.path.abspath(path))
    return hashlib.sha256(normalized.encode()).hexdigest()


def _retained_thumbnail_ids(paths=None):
    if paths is None:
        from . import settings
        paths = settings.recent_files() + settings.favorites()
    return {_thumbnail_path_id(path) for path in paths}


def _types():
    from . import gpu_raster as g
    return {name: getattr(g, name) for name in (
        "VectorPage", "VectorPath", "VectorImage", "VectorLinearGradient",
        "VectorRadialGradient", "ClipPush", "ClipStrokePush", "ClipPop",
        "GroupPush", "GroupPop", "MaskBegin", "MaskEnd")}


def _image_digest(pixels, hashes):
    # Per serialization only: scene/images keep bytes alive, so identities
    # cannot be reused. Do not hash large bytes again as dictionary keys.
    identity = id(pixels)
    if identity not in hashes:
        hashes[identity] = hashlib.sha256(pixels).hexdigest()
    return hashes[identity]


def _encode(value, image_hashes=None):
    from .scene_transfer import PackedCommands
    if isinstance(value, PackedCommands):
        value = tuple(value)
    if image_hashes is None:
        image_hashes = {}
    if is_dataclass(value):
        referenced = type(value).__name__ == "VectorImage" and value.source_index is not None
        encoded = {"type": type(value).__name__, "fields": {
            f.name: _encode(getattr(value, f.name), image_hashes) for f in fields(value)
            if not (referenced and f.name == "pixels")}}
        if referenced:
            encoded["fields"]["pixels"] = {
                "image_ref": value.source_index,
                "sha256": _image_digest(value.pixels, image_hashes)}
        return encoded
    if isinstance(value, bytes):
        return {"bytes": base64.b64encode(value).decode("ascii")}
    if isinstance(value, (tuple, list)):
        return [_encode(v, image_hashes) for v in value]
    return value


def _decode(value, types, images=None, image_hashes=None):
    if image_hashes is None:
        image_hashes = {}
    if isinstance(value, list):
        return tuple(_decode(v, types, images, image_hashes) for v in value)
    if isinstance(value, dict):
        if "image_ref" in value:
            pixels = images[value["image_ref"]]
            if _image_digest(pixels, image_hashes) != value["sha256"]:
                raise ValueError("source image changed")
            return pixels
        if set(value) == {"bytes"}:
            return base64.b64decode(value["bytes"], validate=True)
        cls = types[value["type"]]
        return cls(**{k: _decode(v, types, images, image_hashes)
                      for k, v in value["fields"].items()})
    return value


def _connect():
    from .paths import user_data_dir
    root = Path(user_data_dir()) / "cache"
    root.mkdir(parents=True, exist_ok=True)
    db = sqlite3.connect(str(root / "gpu-scenes.sqlite3"), timeout=0.1)
    try:
        limit = _storage_limit()
        db.execute("PRAGMA auto_vacuum=FULL")
        db.execute("PRAGMA max_page_count=%d" % max(4, limit // 4096))
        db.execute("PRAGMA mmap_size=%d" % min(limit, MAX_MAPPED_BYTES))
        version, = db.execute("PRAGMA user_version").fetchone()
        if version == 0:
            db.execute("CREATE TABLE IF NOT EXISTS scenes (key TEXT PRIMARY KEY, data BLOB, used REAL)")
            db.execute("CREATE INDEX IF NOT EXISTS scenes_used ON scenes(used)")
            db.execute(f"PRAGMA user_version={CACHE_SCHEMA_VERSION}")
        elif version != CACHE_SCHEMA_VERSION:
            raise sqlite3.DatabaseError("Unsupported GPU cache schema")
    except sqlite3.Error:
        db.close()
        raise
    return db


def _digest_key(digest, page, scale, aggressive):
    try:
        from . import _path_packer
        abi_version = getattr(_path_packer, "GPU_ABI_VERSION", None)
    except ImportError:
        abi_version = None
    if abi_version is None:
        from .d2d_backend import ABI_VERSION as abi_version
    import pymupdf
    identity = (SCENE_FORMAT_VERSION, abi_version, pymupdf.VersionBind,
                digest, page, float(scale), bool(aggressive))
    default_import = "0" if os.environ.get("LEAFLET_DX12_TILES") == "0" else "1"
    if os.environ.get("LEAFLET_DX12_COLOR_IMPORT", default_import) == "1":
        identity += ("decoder-icc-v1",)
        if os.environ.get("LEAFLET_DX12_CMYK", default_import) == "1":
            identity += ("dx12-cmyk-17-v1",)
        if os.environ.get("LEAFLET_CMYK_PAGE", default_import) == "1" and default_import == "1":
            identity += ("dx12-ink-page-v1",)
    return hashlib.sha256(repr(identity).encode()).hexdigest()


def key(document, page, scale, aggressive, *, on_ready=None, defer_ready=False):
    # In-memory edits, protected documents and annotation overlays must not
    # share the original file's cache or persist decrypted content.
    try:
        if not getattr(document, "disk_render_cache", True) or not _limit():
            return None
        if (document.render_generation or document._doc.is_dirty or
                document.password_protected or document._has_annotation_overlay() or
                not getattr(document, "_disk_cache_source", None)):
            return None
        path, original = document._disk_cache_source
        current = os.stat(path)
        revision = (current.st_size, current.st_mtime_ns, current.st_ctime_ns)
        if revision != original:
            return None
        digest = getattr(document, "_disk_cache_digest", None)
        if digest is None:
            job = getattr(document, "_disk_cache_hash_job", None)
            if job is None:
                from .file_digest import FileDigest
                job = document._disk_cache_hash_job = FileDigest(path, revision)
            digest = job.value()
            if digest is None:
                if on_ready is not None:
                    # Capture only immutable scene metadata, never the document.
                    job.defer((page, scale, aggressive), lambda value:
                              on_ready(_digest_key(value, page, scale, aggressive)))
                return None
            document._disk_cache_digest = digest
        result = _digest_key(digest, page, scale, aggressive)
        if defer_ready and on_ready is not None:
            document._disk_cache_hash_job.defer(
                (page, scale, aggressive), lambda _digest: on_ready(result))
            return None
        return result
    except (OSError, AttributeError, ValueError):
        return None


def _source_pixels(page, payload):
    """Replay image callbacks only; cached paths/glyphs/effects stay untouched."""
    refs = set()
    def collect(node):
        if isinstance(node, dict):
            if "image_ref" in node:
                refs.add(node["image_ref"])
            for child in node.values():
                collect(child)
        elif isinstance(node, list):
            for child in node:
                collect(child)
    collect(payload)
    if not refs:
        return {}
    if page is None:
        raise ValueError("source page required")
    from .gpu_raster import _DisplayListDevice, _mupdf
    scale = payload["fields"]["raster_scale"]
    recorder = _DisplayListDevice(tuple(page.rect), scale)
    pixels = {}
    class ImagesOnly(_mupdf.FzDevice2):
        def __init__(self):
            super().__init__()
            self.index = 0
            self.use_virtual_fill_image()
            self.use_virtual_begin_tile()

        def begin_tile(self, *_args):
            return 0

        def fill_image(self, *args):
            index = self.index
            self.index += 1
            if index not in refs:
                return
            recorder.fill_image(*args)
            if not recorder.failure and recorder.items:
                pixels[index] = recorder.items.pop().pixels
    device = ImagesOnly()
    _mupdf.fz_run_page(page.this, device, _mupdf.FzMatrix(), _mupdf.FzCookie())
    if recorder.failure or refs != set(pixels):
        raise ValueError("source image replay failed")
    return pixels


def _serialize_scene(scene):
    if scene.compiled_packet:
        from .scene_cache_packet import encode
        return encode(scene)
    raw = json.dumps(_encode(scene), separators=(",", ":"), allow_nan=False).encode()
    if len(raw) > MAX_DECODED:
        raise ValueError("scene exceeds decoded budget")
    return zlib.compress(raw, 1)


def _deserialize_scene(data, page):
    from .scene_cache_packet import MAGIC, decode
    if data.startswith(MAGIC):
        return decode(data)
    decoder = zlib.decompressobj()
    raw = decoder.decompress(data, MAX_DECODED + 1)
    if len(raw) > MAX_DECODED or not decoder.eof:
        raise ValueError("invalid legacy scene")
    payload = json.loads(raw)
    return _decode(payload, _types(), _source_pixels(page, payload))


def load(cache_key, page=None):
    if cache_key is None or not _limit():
        return None
    db = None
    try:
        db = _connect()
        from .scene_cache_packet import MAX_BLOB
        row = db.execute("SELECT data FROM scenes WHERE key=? AND length(data)<=?",
                         (cache_key, MAX_BLOB)).fetchone()
        if row is None:
            return None
        scene = _deserialize_scene(row[0], page)
        if type(scene).__name__ != "VectorPage" or not scene.supported:
            return None
        db.execute("UPDATE scenes SET used=julianday('now') WHERE key=?", (cache_key,))
        db.commit()
        return scene
    except (OSError, sqlite3.Error, ValueError, KeyError, TypeError, RuntimeError,
            zlib.error, RecursionError, ImportError, MemoryError):
        return None
    finally:
        if db is not None:
            db.close()


def save(cache_key, scene):
    if getattr(scene, "viewport", None) is not None:
        return
    if cache_key is None or not scene.supported or not _limit():
        return
    try:
        data = _serialize_scene(scene)
    except (ValueError, TypeError, RecursionError, RuntimeError, MemoryError):
        return
    _save_blob(cache_key, data)


def _save_blob(cache_key, data):
    db = None
    try:
        # Reserve space for SQLite's index and page overhead within 100 MiB.
        budget = _storage_limit() * 9 // 10
        if len(data) > budget:
            return
        db = _connect()
        db.execute("BEGIN IMMEDIATE")
        if cache_key.startswith("thumbnail-v1:"):
            # Read history under the same write lock as insertion: removal's
            # pruning transaction cannot race a late worker result back in.
            if cache_key.split(":")[1] not in _retained_thumbnail_ids():
                return
            db.execute("DELETE FROM scenes WHERE key LIKE ?",
                       ("thumbnail-v1:" + cache_key.split(":")[1] + ":%",))
        elif not _limit():
            return
        db.execute("DELETE FROM scenes WHERE key=?", (cache_key,))
        total = db.execute("SELECT coalesce(sum(length(data)),0) FROM scenes").fetchone()[0]
        if total + len(data) > budget:
            oldest_sql = _oldest_scenes_sql(db) + " LIMIT 1"
            while total + len(data) > budget:
                victim, size = db.execute(oldest_sql).fetchone()
                db.execute("DELETE FROM scenes WHERE key=?", (victim,))
                total -= size
        db.execute("INSERT INTO scenes VALUES(?,?,julianday('now'))", (cache_key, data))
        db.commit()
    except (OSError, sqlite3.Error, ValueError, TypeError, RecursionError, RuntimeError, MemoryError):
        pass
    finally:
        if db is not None:
            db.close()


def load_thumbnail(cache_key):
    return _load_cached_png(cache_key, "thumbnail-v1:", 524288)


def _load_cached_png(cache_key, prefix, max_bytes):
    if not cache_key:
        return None
    key = prefix + cache_key
    db = None
    try:
        db = _connect()
        row = db.execute("SELECT data FROM scenes WHERE key=? AND length(data)<=?",
                         (key, max_bytes)).fetchone()
        if row is None or not row[0].startswith(b"\x89PNG\r\n\x1a\n"):
            return None
        db.execute("UPDATE scenes SET used=julianday('now') WHERE key=?", (key,))
        db.commit()
        return row[0]
    except (OSError, sqlite3.Error):
        return None
    finally:
        if db is not None:
            db.close()


def save_thumbnail(cache_key, png):
    if (cache_key and len(png) <= 524288 and
            png.startswith(b"\x89PNG\r\n\x1a\n")):
        _save_blob("thumbnail-v1:" + cache_key, png)


def thumbnail_key(path, revision, renderer):
    identity = hashlib.sha256(repr((revision, renderer)).encode()).hexdigest()
    return _thumbnail_path_id(path) + ":" + identity


def load_reader_preview(cache_key):
    if _limit():
        return _load_cached_png(cache_key, "reader-preview-v1:", 4 * 1024 * 1024)
    return None


def save_reader_preview(cache_key, png):
    if len(png) <= 4 * 1024 * 1024:
        _save_blob("reader-preview-v1:" + cache_key, png)


def prune_thumbnails(paths):
    """Remove all revisions of files absent from both home lists."""
    from .paths import user_data_dir
    if not (Path(user_data_dir()) / "cache" / "gpu-scenes.sqlite3").exists():
        return
    db = None
    try:
        db = _connect()
        db.execute("BEGIN IMMEDIATE")
        retained = _retained_thumbnail_ids(paths)
        rows = db.execute("SELECT key FROM scenes WHERE key LIKE 'thumbnail-v1:%'").fetchall()
        db.executemany("DELETE FROM scenes WHERE key=?", [
            (key,) for key, in rows if key.split(":")[1] not in retained])
        db.commit()
    except (OSError, sqlite3.Error):
        pass
    finally:
        if db is not None:
            db.close()


def trim():
    """Apply the shared budget; scene-cache Off keeps only bounded home previews."""
    db = None
    try:
        db = _connect()
        db.execute("BEGIN IMMEDIATE")
        if not _limit():
            db.execute("DELETE FROM scenes WHERE key NOT LIKE 'thumbnail-v1:%'")
        budget = _storage_limit() * 9 // 10
        rows = db.execute(_oldest_scenes_sql(db)).fetchall()
        total = sum(size for _, size in rows)
        for cache_key, size in rows:
            if total <= budget:
                break
            db.execute("DELETE FROM scenes WHERE key=?", (cache_key,))
            total -= size
        db.commit()
    except (OSError, sqlite3.Error):
        pass
    finally:
        if db is not None:
            db.close()
