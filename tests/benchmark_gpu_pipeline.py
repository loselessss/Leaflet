"""Manual Windows GPU benchmark; fresh scenes, no raster/group snapshot reuse.

Run with ``python -m tests.benchmark_gpu_pipeline --help``. Input PDFs and
generated measurements stay outside source control. Sharp timings include the
reader's 30 ms polling cadence; direct timings include synchronized readback.
Request mode times only the queueing call, then cancels outside the timer.
Scene mode times retained-scene construction without rendering or worker work.
Completed mode includes readback and end_frame, using the direct command list
when a scene no longer needs a sharp worker. Immutable upload is always excluded.
"""
import argparse
from collections import Counter
import ctypes
import hashlib
import json
import math
import os
from pathlib import Path
import statistics
import time

import pymupdf

from pdfeditor.gpu_raster import vector_page_from_pymupdf


def process_memory():
    class Counters(ctypes.Structure):
        _fields_ = [("cb", ctypes.c_uint32), ("faults", ctypes.c_uint32)] + [
            (name, ctypes.c_size_t) for name in ("peak_rss", "rss", "peak_paged",
            "paged", "peak_nonpaged", "nonpaged", "commit", "peak_commit", "private")]
    counters = Counters()
    counters.cb = ctypes.sizeof(counters)
    read = ctypes.WinDLL("psapi").GetProcessMemoryInfo
    read.argtypes = [ctypes.c_void_p, ctypes.POINTER(Counters), ctypes.c_uint32]
    if not read(ctypes.c_void_p(-1), ctypes.byref(counters), counters.cb):
        raise ctypes.WinError(ctypes.get_last_error())
    return {name + "_mib": getattr(counters, name) / 1024**2
            for name in ("peak_rss", "rss", "peak_commit", "private")}


def render_sample(surface, retained, transform, width, height, mode, poll_seconds):
    if mode == "request":
        started = time.perf_counter()
        try:
            if not surface.request_sharp_scene(retained, transform):
                raise RuntimeError("fresh sharp job was not queued")
            elapsed = (time.perf_counter() - started) * 1000
            return elapsed, elapsed, None, None, 0
        finally:
            surface.cancel_sharp()
            time.sleep(.025)  # Drain cancellation outside the timer.
    started = time.perf_counter()
    first_tile = None
    try:
        surface.take_drawn_tile_backends()
        queued = mode in ("sharp", "completed") and surface.request_sharp_scene(retained, transform)
        if mode == "sharp" and not queued:
            raise RuntimeError("fresh sharp job was not queued")
        if queued:
            submitted = time.perf_counter()
            while True:
                status = surface.sharp_status()
                if first_tile is None and status in (2, 3):
                    first_tile = (time.perf_counter() - started) * 1000
                if status == 2:
                    break
                if time.perf_counter() - started > 30:
                    raise TimeoutError("sharp preparation exceeded 30 seconds")
                time.sleep(poll_seconds)
            finished = time.perf_counter()
            surface.begin_frame(0xffffffff)
            if not surface.draw_sharp_scene(retained, transform):
                raise RuntimeError("completed sharp frame missing")
        else:
            surface.begin_frame(0xffffffff)
            surface.draw_scene(retained, transform, reuse_groups=False)
            submitted = time.perf_counter()
        pixels = surface.read_pixels_bgra(width, height)
        if mode == "direct":
            finished = time.perf_counter()
        surface.end_frame()
        if mode == "completed":
            finished = time.perf_counter()
        return ((finished - started) * 1000, (submitted - started) * 1000, first_tile, pixels,
                surface.take_drawn_tile_backends())
    except Exception:
        try:
            surface.end_frame()
        except OSError:
            pass
        raise
    finally:
        surface.cancel_sharp()


def main():
    from PyQt5.QtWidgets import QApplication
    from pdfeditor.reader_view import ReaderPageView
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pdf", nargs="+", type=Path)
    parser.add_argument("--library", action="append", default=[], metavar="NAME=DLL",
                        help="Repeat to interleave builds in alternating order.")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--repeats", type=int, default=15)
    parser.add_argument("--repeated-zoom", action="store_true",
                        help="Keep each scene and vary scale per sample, preventing pixel-cache hits.")
    parser.add_argument("--rust-scene", action="store_true",
                        help="Use the production Rust compiler and native packet importer.")
    parser.add_argument("--rust-surface", action="store_true",
                        help="Use the Rust FFI GpuSurface instead of Python ctypes D2DSurface.")
    parser.add_argument("--mode", choices=("direct", "sharp", "request", "scene", "completed"), default="sharp")
    parser.add_argument("--no-alpha-fusion", action="store_true",
                        help="Keep separate raster alpha masks for a baseline comparison.")
    parser.add_argument("--no-alpha-stream", action="store_true",
                        help="Fold alpha after extracting all images, for a baseline comparison.")
    parser.add_argument("--raster-scale", type=float, default=1,
                        help="Source image density bucket, independent of viewport zoom.")
    parser.add_argument("--poll-ms", type=float, default=30,
                        help="Sharp completion polling interval, matching the reader by default.")
    parser.add_argument("--viewport", nargs=2, type=int, metavar=("WIDTH", "HEIGHT"), default=(1200, 900),
                        help="Physical viewport dimensions in pixels.")
    parser.add_argument("--dpi", type=float, default=96, help="Display DPI, with 96 representing 100%%.")
    args = parser.parse_args()
    libraries = []
    for spec in args.library:
        name, separator, path = spec.partition("=")
        if not separator or not name or Path(name).name != name:
            parser.error("--library must be NAME=DLL, with a plain output folder name")
        libraries.append((name, Path(path)))
    if not libraries:
        libraries = [("current", None)]
    if len({name for name, _ in libraries}) != len(libraries):
        parser.error("library names must be unique")
    if args.repeats < 2:
        parser.error("--repeats must be at least 2")
    if args.repeated_zoom and args.mode not in ("sharp", "completed"):
        parser.error("--repeated-zoom requires sharp or completed mode")
    if not math.isfinite(args.raster_scale) or args.raster_scale < 1:
        parser.error("--raster-scale must be finite and at least 1")
    if not 0 < args.poll_ms <= 1000:
        parser.error("--poll-ms must be greater than 0 and at most 1000")
    if min(args.viewport) <= 0 or not math.isfinite(args.dpi) or args.dpi <= 0:
        parser.error("--viewport and --dpi must be positive")
    args.output.mkdir(parents=True, exist_ok=True)
    os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
    app = QApplication.instance() or QApplication([])
    app.setQuitOnLastWindowClosed(False)
    user32 = ctypes.WinDLL("user32", use_last_error=True)
    user32.CreateWindowExW.argtypes = [ctypes.c_uint32, ctypes.c_wchar_p,
        ctypes.c_wchar_p, ctypes.c_uint32, *([ctypes.c_int] * 4),
        *([ctypes.c_void_p] * 4)]
    user32.CreateWindowExW.restype = ctypes.c_void_p
    user32.DestroyWindow.argtypes = [ctypes.c_void_p]
    width, height = args.viewport
    dip_width, dip_height = width * 96 / args.dpi, height * 96 / args.dpi
    results = {"viewport": [width, height], "dpi": args.dpi, "repeats": args.repeats,
               "poll_ms": args.poll_ms if args.mode in ("sharp", "completed") else None,
               "raster_scale": args.raster_scale,
               "rust_surface": args.rust_surface,
               "alpha_fusion": not args.no_alpha_fusion,
               "alpha_stream": not args.no_alpha_stream and not args.no_alpha_fusion,
               "mode": args.mode,
               "metric": {
                   "scene": "fresh retained-scene construction; immutable resources prepared outside timer (ms)",
                   "request": "request_sharp_scene call until return; immediate cancellation after timer (ms)",
                   "sharp": "fresh scene request to complete sharp atlas (ms)",
                   "completed": "fresh scene render to synchronized readback and end_frame; worker or direct (ms)",
                   "direct": "begin + fresh exact replay + synchronized BGRA readback (ms)"}[args.mode],
               "snapshot_reuse": False, "repeated_zoom": args.repeated_zoom, "documents": []}
    if args.repeated_zoom:
        results["metric"] = "same scene, distinct scales: request to complete atlas, readback and end_frame (ms)"
    for filename in args.pdf:
        started = time.perf_counter()
        with pymupdf.open(filename) as pdf:
            page = pdf[0]
            page_width, page_height = page.rect.width, page.rect.height
            if args.rust_scene:
                from pdfeditor.rust_scene_compiler import compile_vector_page
                scene = compile_vector_page(page, raster_scale=args.raster_scale)
            else:
                scene = vector_page_from_pymupdf(page, raster_scale=args.raster_scale,
                                               fuse_alpha=not args.no_alpha_fusion,
                                               stream_alpha=not args.no_alpha_stream)
        extraction_ms = (time.perf_counter() - started) * 1000
        if not scene.supported:
            raise RuntimeError(f"{filename}: {scene.reason}")
        record = {"file": filename.name, "sha256": hashlib.sha256(filename.read_bytes()).hexdigest(),
                  "page_size": [page_width, page_height], "extraction_ms": extraction_ms,
                  "commands": scene.command_count if args.rust_scene else dict(Counter(type(item).__name__ for item in scene.drawables)),
                  "rust_scene": args.rust_scene,
                  "features": scene.features, "runs": []}
        if args.rust_surface:
            from pdfeditor._path_packer import GpuSurface as SurfaceClass
        else:
            from pdfeditor.d2d_backend import D2DSurface as SurfaceClass
        lanes = []
        try:
            for name, library in libraries:
                hwnd = user32.CreateWindowExW(0, "STATIC", "GPU benchmark", 0,
                    0, 0, width, height, None, None, None, None)
                if not hwnd:
                    raise ctypes.WinError(ctypes.get_last_error())
                view = ReaderPageView(use_opengl=False)
                lane = {"name": name, "view": view, "hwnd": hwnd}
                lanes.append(lane)
                surface = SurfaceClass(hwnd, width, height, args.dpi, path=None if library is None else str(library))
                lane["surface"] = surface
                view._d2d_surface = surface
                view._page_sizes = {0: (page_width, page_height)}
                started = time.perf_counter()
                if not args.rust_scene:
                    view._native_vector_draws(0, scene)
                    lane["draws"] = view._d2d_vector_paths[0][1]
                lane["make_scene"] = (lambda s=surface: s.create_rust_scene(scene, page_width, page_height)) if args.rust_scene else (
                    lambda s=surface, lane=lane: s.create_scene(page_width, page_height, lane["draws"]))
                lane["result"] = {"name": name, "upload_ms": (time.perf_counter() - started) * 1000,
                    "adapter": surface.info.adapter_name, "driver": surface.info.driver, "cases": []}
                if library is not None:
                    lane["result"]["library_sha256"] = hashlib.sha256(library.read_bytes()).hexdigest()
                record["runs"].append(lane["result"])
                (args.output / name).mkdir(exist_ok=True)
            fit = min(dip_width / page_width, dip_height / page_height)
            cases = (("scene", 1.0),) if args.mode == "scene" else (
                ("fit", fit), ("100pct", 1.0), ("200pct", 2.0))
            for name, scale in cases:
                dx, dy = (dip_width - page_width * scale) / 2, (dip_height - page_height * scale) / 2
                for lane in lanes:
                    lane["case"] = {"name": name, "scale": scale, "samples_ms": [],
                                    "submission_ms": [], "first_tile_ms": [], "tile_backend_masks": []}
                    lane["result"]["cases"].append(lane["case"])
                    if args.repeated_zoom:
                        lane["retained"] = lane["make_scene"]()
                for index in range(args.repeats + 3):
                    # Rotate/reverse order to reduce clock/thermal/order bias.
                    rotation = (index // 2) % len(lanes)
                    order = lanes[rotation:] + lanes[:rotation]
                    if index % 2:
                        order = list(reversed(order))
                    for lane in order:
                        case = lane["case"]
                        if "error" in case:
                            continue
                        surface = lane["surface"]
                        # A fresh identity prevents page, group and tile reuse.
                        started = time.perf_counter()
                        retained = lane["retained"] if args.repeated_zoom else lane["make_scene"]()
                        scene_ms = (time.perf_counter() - started) * 1000
                        transform = (scale, 0, 0, scale, dx, dy)
                        if args.repeated_zoom:
                            zoom = scale * (1 + index * .013)
                            transform = (zoom, 0, 0, zoom, (dip_width - page_width * zoom) / 2,
                                         (dip_height - page_height * zoom) / 2)
                        time.sleep(.025)  # Drain Present outside the timer.
                        try:
                            if args.mode == "scene":
                                elapsed, submitted, first_tile, pixels, backends = scene_ms, scene_ms, None, None, 0
                            else:
                                elapsed, submitted, first_tile, pixels, backends = render_sample(
                                    surface, retained, transform, width, height, args.mode, args.poll_ms / 1000)
                            if index in (0, args.repeats + 2) and pixels is not None:
                                image = args.output / lane["name"] / f"{filename.stem}-{name}.bgra"
                                if index: image = image.with_stem(image.stem + "-last")
                                image.write_bytes(pixels)
                            if index >= 3:
                                case["samples_ms"].append(elapsed)
                                case["submission_ms"].append(submitted)
                                if first_tile is not None:
                                    case["first_tile_ms"].append(first_tile)
                                case["tile_backend_masks"].append(backends)
                        except (OSError, RuntimeError, TimeoutError) as error:
                            case["error"] = str(error)
                        finally:
                            if not args.repeated_zoom:
                                retained.close()
                for lane in lanes:
                    if args.repeated_zoom:
                        lane.pop("retained").close()
                    case = lane["case"]
                    if "error" not in case:
                        case["median_ms"] = statistics.median(case["samples_ms"])
                        case["p95_ms"] = sorted(case["samples_ms"])[math.ceil(.95 * args.repeats) - 1]
                        case["submission_median_ms"] = statistics.median(case["submission_ms"])
                        if case["first_tile_ms"]:
                            case["first_tile_median_ms"] = statistics.median(case["first_tile_ms"])
                    print(filename.name, name, lane["name"], case.get("error", round(case.get("median_ms", 0), 2)), flush=True)
        finally:
            record["process_memory"] = process_memory()
            for lane in lanes:
                retained = lane.pop("retained", None)
                if retained is not None:
                    retained.close()
                lane["view"]._release_d2d_surface()
                lane["view"].close()
                lane["view"].deleteLater()
                user32.DestroyWindow(lane["hwnd"])
            app.processEvents()
        results["documents"].append(record)
        (args.output / "results.json").write_text(json.dumps(results, indent=2,
            ensure_ascii=False), encoding="utf-8")


if __name__ == "__main__":
    main()
