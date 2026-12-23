"""Compare an ACB2015 vector span in the Direct2D and DX12 compute renderers.

Build the standalone DLL from a VS Developer shell with
`cargo build --release --locked --manifest-path native/dx12_experiment/Cargo.toml
--target-dir .test-runtime/dx12-experiment/target`.
Run `python -m tools.benchmarks.benchmark_dx12_compute_tiles --help` for measurement options.
The Python harness selects a balanced span from the compiled PDF, supplies the
same paths to both renderers, and measures fresh frames with resident vectors.
"""

import argparse
import ctypes
import json
import math
from pathlib import Path
from statistics import median
import subprocess
from time import perf_counter, sleep

import numpy as np
import pymupdf
from PIL import Image

from pdfeditor.d2d_backend import D2DSurface
from pdfeditor.paths import gpu_scene_worker_command
from pdfeditor.scene_worker_result import load


from tools.dx12_scene import AA_MODES, Timing, build_inputs, load_dx12, unpack_scene


def create_window(width, height):
    user = ctypes.WinDLL("user32")
    pointer = ctypes.c_void_p
    user.CreateWindowExW.argtypes = [
        ctypes.c_uint32, ctypes.c_wchar_p, ctypes.c_wchar_p, ctypes.c_uint32,
        *([ctypes.c_int] * 4), *([pointer] * 4),
    ]
    user.CreateWindowExW.restype = pointer
    user.DestroyWindow.argtypes = [pointer]
    hwnd = user.CreateWindowExW(0, "STATIC", "DX12 benchmark", 0, 0, 0, width, height,
                                None, None, None, None)
    if not hwnd:
        raise ctypes.WinError()
    return user, hwnd


def compare_pixels(reference, candidate, width, height, directory):
    before = np.frombuffer(reference, dtype=np.uint8).reshape(height, width, 4)
    after = np.frombuffer(candidate, dtype=np.uint8).reshape(height, width, 4)
    diff = np.abs(before.astype(np.int16) - after).max(axis=2)
    ink = (before[..., :3] < 255).any(axis=2) | (after[..., :3] < 255).any(axis=2)
    Image.fromarray(before[..., [2, 1, 0, 3]]).save(directory / "direct2d.png")
    Image.fromarray(after[..., [2, 1, 0, 3]]).save(directory / "dx12.png")
    Image.fromarray(np.minimum(diff * 6, 255).astype(np.uint8)).save(directory / "difference.png")
    return {
        "pixels": int(diff.size),
        "ink_pixels": int(ink.sum()),
        "different_pixels": int(np.count_nonzero(diff)),
        "pixels_gt10": int(np.count_nonzero(diff > 10)),
        "pixels_gt32": int(np.count_nonzero(diff > 32)),
        "mean_ink_max_channel_delta": round(float(diff[ink].mean()), 3),
        "max_channel_delta": int(diff.max()),
    }


def run(args):
    args.output.mkdir(parents=True, exist_ok=True)
    packet_path = args.scene or args.output / "acb2015.scene"
    if not args.scene:
        subprocess.run([*gpu_scene_worker_command(), str(args.pdf), str(packet_path),
                        "--page", "0", "--scale", "4", "--timeout", "60"], check=True, timeout=65)
    with packet_path.open("rb") as stream:
        compiled = load(stream)
    if not compiled.supported:
        raise RuntimeError(compiled.reason)
    resources, commands = unpack_scene(compiled.compiled_packet)
    first, last = map(int, args.span.split(":"))
    if not 0 <= first < last <= len(commands):
        raise ValueError("Invalid scene span")
    boxes = [cmd.bounds for cmd in commands[first:last] if cmd.kind == 0 and cmd.bounds]
    if not boxes:
        raise ValueError("Scene span has no fill bounds")
    left = math.floor(min(box[0] for box in boxes) * args.zoom - 8) / args.zoom
    top = math.floor(min(box[1] for box in boxes) * args.zoom - 8) / args.zoom
    width = math.ceil((max(box[2] for box in boxes) - left) * args.zoom + 8)
    height = math.ceil((max(box[3] for box in boxes) - top) * args.zoom + 8)
    if args.viewport:
        width, height = args.viewport
    transform = (args.zoom, 0, 0, args.zoom, -left * args.zoom, -top * args.zoom)
    user, hwnd = create_window(width, height)
    surface = D2DSurface(hwnd, width, height)
    handle = None
    try:
        with pymupdf.open(args.pdf) as pdf:
            page = pdf[0].rect
        payload, draws, counts = build_inputs(surface, resources, commands, first, last)
        library, handle, adapter, plan = load_dx12(args.dll, payload, width, height)
        if surface.info.adapter_name.casefold() != adapter.casefold():
            raise RuntimeError(f"Different adapters: {surface.info.adapter_name!r} and {adapter!r}")
        output = ctypes.create_string_buffer(width * height * 4)

        def direct2d():
            # The page's color bitmap is keyed by scene identity. Use a fresh
            # identity each time so repeating this viewport cannot hit it.
            retained = surface.create_scene(page.width, page.height, draws)
            try:
                began = perf_counter()
                sharp = surface.request_sharp_scene(retained, transform)
                request_ms = (perf_counter() - began) * 1000
                if sharp:
                    while surface.sharp_status() != 2:
                        if perf_counter() - began > 15:
                            raise RuntimeError("Direct2D sharp frame timed out")
                        sleep(0.0005)
                ready_ms = (perf_counter() - began) * 1000
                surface.begin_frame(0xffffffff)
                if sharp:
                    if not surface.draw_sharp_scene(retained, transform):
                        raise RuntimeError("Direct2D sharp frame was not drawn")
                else:
                    surface.draw_scene(retained, transform)
                pixels = surface.read_pixels_bgra(width, height)
                completed = (perf_counter() - began) * 1000
                surface.end_frame()
                return pixels, {
                    "request_ms": request_ms, "completed_ms": completed,
                    "pipeline": "sharp" if sharp else "direct",
                    **({"sharp_ready_ms": ready_ms} if sharp else {}),
                }
            finally:
                surface.cancel_sharp()
                retained.close()

        def render_dx12(render, zoom=args.zoom, origin=(left, top), background=0xffffffff):
            times = Timing()
            began = perf_counter()
            status = render(handle, zoom, *origin, background,
                            AA_MODES.index(args.aa), output, len(output), ctypes.byref(times))
            completed = (perf_counter() - began) * 1000
            if status:
                raise RuntimeError("DX12 frame failed")
            return output.raw, {**{name: getattr(times, name) for name, _ in times._fields_},
                                "including_cpu_readback_ms": completed}

        lanes = [("direct2d", direct2d),
                 ("dx12", lambda: render_dx12(library.leaflet_dx12_render))]
        if args.hybrid:
            hybrid = library.leaflet_dx12_render_hybrid
            hybrid.argtypes = library.leaflet_dx12_render.argtypes
            hybrid.restype = library.leaflet_dx12_render.restype
            lanes.append(("hybrid", lambda: render_dx12(hybrid)))
        samples = {name: [] for name, _ in lanes}
        frames = {}
        for iteration in range(args.repeats + 1):
            for name, render in lanes[::1 if iteration % 2 == 0 else -1]:
                frames[name], row = render()
                if iteration:
                    samples[name].append(row)
        results = {
            "adapter": adapter, "frame_dimensions": [width, height],
            "pdf_origin": [left, top], "zoom": args.zoom,
            "span": [first, last], "commands": last - first, "counts": counts,
            "dx12_aa": args.aa,
            "scene_plan": plan,
            "direct2d_pipeline": samples["direct2d"][0]["pipeline"],
            "medians": {
                name: {key: round(median(row[key] for row in rows), 4)
                       for key, value in rows[0].items() if isinstance(value, float)}
                for name, rows in samples.items()
            },
            "samples": samples,
            "pixel_comparison": compare_pixels(frames["direct2d"], frames["dx12"],
                                               width, height, args.output),
        }
        if args.hybrid:
            def verify_shared_target(dx12_pixels, hybrid_pixels):
                expected = np.frombuffer(dx12_pixels, dtype=np.uint8).reshape(height, width, 4).copy()
                expected[:8, :8] = (255, 0, 255, 255)
                actual = np.frombuffer(hybrid_pixels, dtype=np.uint8).reshape(height, width, 4)
                if not np.array_equal(expected, actual):
                    raise RuntimeError("Shared GPU target differs from the DX12 frame plus the Direct2D marker")

            verify_shared_target(frames["dx12"], frames["hybrid"])
            # Exercise a changed transform and then a return on one retained scene.
            for zoom, origin, background in (
                (args.zoom * .75, (left + 7, top + 11), 0),
                (args.zoom, (left, top), 0xffffffff),
            ):
                dx12_pixels, _ = render_dx12(library.leaflet_dx12_render, zoom, origin, background)
                hybrid_pixels, _ = render_dx12(hybrid, zoom, origin, background)
                verify_shared_target(dx12_pixels, hybrid_pixels)
            results["hybrid_pixels_match"] = True
        (args.output / "results.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
        print(json.dumps({key: value for key, value in results.items() if key != "samples"},
                         indent=2), flush=True)
    finally:
        if handle:
            library.leaflet_dx12_close(handle)
        surface.close()
        user.DestroyWindow(hwnd)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pdf", type=Path, required=True)
    parser.add_argument("--dll", type=Path, required=True)
    parser.add_argument("--scene", type=Path, help="Optional existing packed 4× ACB2015 scene")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--span", default="4596:5377", help="Half-open packed command range")
    parser.add_argument("--zoom", type=float, choices=[1.0, 2.0, 3.0], default=3.0)
    parser.add_argument("--viewport", nargs=2, type=int, metavar=("WIDTH", "HEIGHT"))
    parser.add_argument("--repeats", type=int, default=9)
    parser.add_argument("--aa", choices=AA_MODES, default="auto")
    parser.add_argument("--hybrid", action="store_true",
                        help="Verify DX12 and Direct2D composition on one GPU texture")
    options = parser.parse_args()
    if options.repeats < 1:
        parser.error("--repeats must be positive")
    run(options)
