"""Bounded early Direct2D uploads for a single foreground page."""
import ctypes as c
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import struct
import shutil
import threading

from .dev_trace import worker_finish, worker_start

_HEADER = struct.Struct("<IIIII")
_BUDGET = 32 * 1024 * 1024
_slot = threading.BoundedSemaphore(1)
_executor = ThreadPoolExecutor(max_workers=1, thread_name_prefix="leaflet-gpu-upload")


class StagedUpload:
    @classmethod
    def start(cls, surface, result_path):
        if surface is None or surface.closed:
            return None
        if hasattr(surface, "begin_staged_upload"):
            return surface.begin_staged_upload(result_path)
        if not _slot.acquire(blocking=False):
            return None
        try:
            return cls(surface, result_path)
        except (AttributeError, ImportError, OSError, RuntimeError):
            _slot.release()
            return None
        except BaseException:
            _slot.release()
            raise

    def __init__(self, surface, result_path):
        from .d2d_backend import _check_hresult, _image_unpacker
        self.surface = surface
        self._stream = Path(result_path).with_suffix(".resources")
        self._handle = c.c_void_p()
        library = surface._library
        begin = library.spdf_d2d_begin_staged_upload
        begin.argtypes = [c.c_void_p, c.POINTER(c.c_void_p)]
        begin.restype = c.c_int32
        self._upload_bitmap = library.spdf_d2d_stage_bitmap
        self._upload_bitmap.argtypes = [
            c.c_void_p, c.c_uint32, c.c_uint32, c.c_uint32, c.c_uint32,
            c.c_void_p, c.c_size_t, c.c_void_p]
        self._upload_bitmap.restype = c.c_int32
        self._upload_path = library.spdf_d2d_stage_path
        self._upload_path.argtypes = [c.c_void_p, c.c_uint32, c.c_uint32, c.c_void_p, c.c_size_t]
        self._upload_path.restype = c.c_int32
        self._upload_group = library.spdf_d2d_stage_group
        self._upload_group.argtypes = [c.c_void_p, c.c_uint32, c.c_void_p, c.c_size_t]
        self._upload_group.restype = c.c_int32
        self.uploaded_groups = 0
        self._finish = library.spdf_d2d_import_staged_rust_scene
        self._finish.argtypes = [
            c.c_void_p, c.c_void_p, c.c_size_t, c.c_float, c.c_float,
            c.POINTER(c.c_void_p), c.c_void_p, c.c_void_p]
        self._finish.restype = c.c_int32
        self._release = library.spdf_d2d_end_staged_upload
        self._release.argtypes = [c.c_void_p]
        self._release.restype = None
        self._decoder = c.cast(_image_unpacker(), c.c_void_p)
        self._stop = threading.Event()
        self._closing = False
        self.uploaded = 0
        hr = begin(surface._handle, c.byref(self._handle))
        if hr < 0:
            raise OSError(f"GPU staging context failed: HRESULT 0x{hr & 0xffffffff:08X}")
        try:
            self._future = _executor.submit(self._transfer)
        except BaseException:
            self._release(self._handle)
            raise

    def _transfer(self):
        offset = 0
        # Close the file before returning control to the result-directory owner.
        stream = None
        try:
            while not self._stop.is_set():
                if stream is None:
                    try:
                        stream = self._stream.open("rb", buffering=0)
                    except FileNotFoundError:
                        self._stop.wait(.002)
                        continue
                header = stream.read(_HEADER.size)
                if len(header) == _HEADER.size:
                    index, width, height, stride, length = _HEADER.unpack(header)
                    if not 0 < length <= _BUDGET:
                        raise ValueError("invalid early GPU resource size")
                    data = stream.read(length)
                    if len(data) == length:
                        pointer = c.c_char_p(data)
                        stage_label = ("스테이징 비트맵 업로드" if width else
                                       "스테이징 그룹 업로드" if stride == 1 else
                                       "스테이징 경로 업로드")
                        token = worker_start("GPU Upload", stage_label)
                        try:
                            if width:
                                hr = self._upload_bitmap(
                                    self._handle, index, width, height, stride, pointer, length, self._decoder)
                            elif stride == 1:
                                hr = self._upload_group(self._handle, height, pointer, length)
                                if hr == 0:
                                    self.uploaded_groups += 1
                            else:
                                hr = self._upload_path(self._handle, index, height, pointer, length)
                            if hr < 0:
                                raise OSError(f"early GPU resource upload failed: HRESULT 0x{hr & 0xffffffff:08X}")
                        finally:
                            worker_finish(token)
                        self.uploaded += 1
                        offset = stream.tell()
                        continue
                stream.seek(offset)
                self._stop.wait(.002)
        finally:
            if stream is not None:
                stream.close()

    def seal(self):
        self._stop.set()

    def done(self):
        return self._future.done()

    def create_scene(self, scene, width, height):
        if not self.done() or self._closing:
            return None
        try:
            self._future.result()
            if not self.uploaded:
                return None
            if scene.requires_luminosity:
                self.surface._ensure_luminosity_table()
            payload = scene.to_bytes()
            handle = c.c_void_p()
            from .d2d_backend import D2DScene, _check_hresult
            _check_hresult(self._finish(
                self.surface._handle, c.c_char_p(payload), len(payload),
                width, height, c.byref(handle), self._decoder, self._handle),
                "staged GPU scene import")
            result = D2DScene(self.surface, handle)
            self.surface._scenes.add(result)
            return result
        except (OSError, RuntimeError, ValueError):
            return None

    def close(self, cleanup=None):
        if not self._closing:
            self._closing = True
            self.seal()
            self._future.add_done_callback(self._close_finished)

        if cleanup is not None:
            self._future.add_done_callback(lambda future: shutil.rmtree(cleanup, ignore_errors=True))

    def _close_finished(self, future):
        self._release(self._handle)
        _slot.release()
