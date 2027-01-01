"""Cold retained-scene replay, including backdrop-dependent nested groups."""
from contextlib import closing
import ctypes
import os
from pathlib import Path
import time
import unittest
import unittest.mock

import pymupdf

from pdfeditor.d2d_backend import D2DSurface
from pdfeditor.gpu_raster import vector_page_from_pymupdf
from pdfeditor.rust_scene_compiler import compile_vector_page
from tests.test_gpu_raster import (blended_mask_pdf_bytes,
                                  nonisolated_nested_blend_pdf_bytes)


@unittest.skipUnless(os.name == "nt", "Direct2D requires Windows")
class CompositeIntegrationTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.user32 = ctypes.WinDLL("user32", use_last_error=True)
        cls.user32.CreateWindowExW.argtypes = [
            ctypes.c_uint32, ctypes.c_wchar_p, ctypes.c_wchar_p, ctypes.c_uint32,
            ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
            ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p]
        cls.user32.CreateWindowExW.restype = ctypes.c_void_p
        cls.user32.DestroyWindow.argtypes = [ctypes.c_void_p]

    def setUp(self):
        self.hwnd = self.user32.CreateWindowExW(
            0, "STATIC", "composite test", 0, 0, 0, 64, 64,
            None, None, None, None)
        self.assertTrue(self.hwnd)
        self.surface = D2DSurface(self.hwnd, 64, 64)

    def tearDown(self):
        self.surface.close()
        self.user32.DestroyWindow(self.hwnd)

    def check_retained(self, data):
        with pymupdf.open(stream=data, filetype="pdf") as pdf:
            scene = vector_page_from_pymupdf(pdf[0])
            self.assertTrue(scene.supported, scene.reason)
            self.assertNotIn("cpu-island", scene.features)
            compiled = compile_vector_page(pdf[0])
            self.assertTrue(compiled.supported, compiled.reason)
            reference = pdf[0].get_pixmap(matrix=pymupdf.Matrix(.2, .2))
            with closing(self.surface.create_rust_scene(
                    compiled, pdf[0].rect.width, pdf[0].rect.height)) as retained:
                for _ in range(2):  # Both initial replay and cached replay.
                    self.surface.begin_frame(0xffffffff)
                    self.surface.draw_scene(retained, (.2, 0, 0, .2, 0, 0))
                    actual = self.surface.read_pixels_bgra(64, 64)
                    self.surface.end_frame()
                    for x, y in ((2, 2), (10, 20), (25, 25), (50, 10), (35, 30), (50, 40)):
                        offset = (y * 64 + x) * 4
                        rgb = tuple(reversed(actual[offset:offset + 3]))
                        expected = reference.pixel(x, y)
                        tol = 6 if "gpu-luminosity" in compiled.features else 3
                        self.assertTrue(all(abs(a - b) <= tol for a, b in zip(rgb, expected)),
                                        (x, y, rgb, expected))

    def test_cold_retained_luminosity_mask_prepares_color_table(self):
        self.assertFalse(hasattr(self.surface, "_luminosity_profile"))
        self.check_retained(blended_mask_pdf_bytes(image=True))
        self.assertTrue(hasattr(self.surface, "_luminosity_profile"))

    def test_sharp_vector_pass_preserves_foreground_and_backdrop_order(self):
        surface = self.surface
        path = surface.create_path((("move", 8, 8), ("line", 56, 8), ("line", 56, 56),
                                    ("line", 8, 56), ("close",)))
        edge = surface.create_path((("move", 0, 32), ("line", 64, 32)))
        try:
            dll = Path(__file__).resolve().parents[1] / "native/bin/leaflet_dx12_experiment.dll"
            policy = os.environ.get("LEAFLET_DX12_TILES")
            for isolated, knockout, repeats in ((True, False, 1), (False, False, 24), (True, True, 24)):
                with self.subTest(isolated=isolated, knockout=knockout):
                    group = [("composite_push", 0, .5, knockout, isolated),
                             *([("path", path, 0xff2080e0, None, 0, None, None)] * 3),
                             ("composite_pop", None)]
                    draws = [("path", edge, None, 0xffe82010, 12, None, None),
                             *(group * repeats), ("path", edge, None, 0xff30b020, 2, None, None)]
                    has_dx12 = dll.is_file() and surface.info.driver == "hardware" and policy != "0"
                    eligible = has_dx12
                    expected_backends = (1,)
                    if eligible:
                        expected_backends = (2, 3) if policy in ("1", "prefer") else (1, 2, 3)
                    self._check_vector_pass_pixels(draws, expected_backends)
        finally:
            edge.close()
            path.close()

    def _check_vector_pass_pixels(self, draws, expected_backends):
        surface = self.surface
        transform = (1, 0, 0, 1, 0, 0)
        reference = None
        warm_deadline = time.monotonic() + 3.0
        while True:
            with closing(surface.create_scene(64, 64, draws)) as retained:
                if reference is None:
                    surface.begin_frame(0xffffffff)
                    surface.draw_scene(retained, transform)
                    reference = surface.read_pixels_bgra(64, 64)
                    surface.end_frame()
                surface.take_drawn_tile_backends()
                self.assertTrue(surface.request_sharp_scene(retained, transform))
                deadline = time.monotonic() + 10
                status = surface.sharp_status()
                while status in (1, 3) and time.monotonic() < deadline:
                    time.sleep(.005)
                    status = surface.sharp_status()
                self.assertEqual(status, 2)
                surface.begin_frame(0xffffffff)
                self.assertTrue(surface.draw_sharp_scene(retained, transform))
                backends = surface.take_drawn_tile_backends()
                actual = surface.read_pixels_bgra(64, 64)
                surface.end_frame()
            if hasattr(surface._library, "spdf_d2d_take_drawn_tile_backends") and (
                    backends not in expected_backends and backends == 1 and time.monotonic() < warm_deadline):
                time.sleep(.15)
                continue
            break
        if hasattr(surface._library, "spdf_d2d_take_drawn_tile_backends"):
            self.assertIn(backends, expected_backends)
        for x, y in ((4, 32), (28, 28), (28, 32), (28, 50), (4, 50)):
            offset = (y * 64 + x) * 4
            delta = [abs(a - b) for a, b in zip(actual[offset:offset + 4], reference[offset:offset + 4])]
            self.assertLessEqual(max(delta), 2, (x, y, delta))

    def test_compiled_illustration_preserves_alpha_clip_and_foreground(self):
        from itertools import product
        from tests.test_gpu_regions import illustration_pdf

        for dpi, angle, clipped in product((96, 192), (0, 90), (False, True)):
            self.surface.resize(400, 400, dpi)
            with self.subTest(dpi=dpi, rotation=angle, clipped=clipped), pymupdf.open(
                    stream=illustration_pdf(clip=clipped, rotation=angle), filetype="pdf") as pdf:
                page = pdf[0]
                scene = vector_page_from_pymupdf(page)
                self.assertTrue(scene.supported, scene.reason)
                self.assertIn("complex-illustration", scene.features)
                reference = page.get_pixmap(alpha=False)
                compiled = compile_vector_page(page)
                self.assertTrue(compiled.supported, compiled.reason)
                with closing(self.surface.create_rust_scene(compiled, 400, 400)) as retained:
                    # This source-over-only scene can use the direct command
                    # list path; request_sharp_scene correctly declines it.
                    self.surface.begin_frame(0xffffffff)
                    scale = 96 / dpi  # Keep the same physical pixels.
                    self.surface.draw_scene(retained, (scale, 0, 0, scale, 0, 0), reuse_groups=False)
                    actual = self.surface.read_pixels_bgra(400, 400)
                    self.surface.end_frame()
                for px, py in ((10, 10), (25, 365), (25, 375), (35, 365), (35, 375)):
                    point = pymupdf.Point(px, py) * page.rotation_matrix
                    x, y = int(point.x), int(point.y)
                    offset = (y * 400 + x) * 4
                    rgb = tuple(reversed(actual[offset:offset + 3]))
                    expected = reference.pixel(x, y)
                    self.assertTrue(all(abs(a - b) <= 3 for a, b in zip(rgb, expected)),
                                    (clipped, x, y, rgb, expected))

    def test_retained_nonisolated_group_with_nested_blend(self):
        self.check_retained(nonisolated_nested_blend_pdf_bytes(0.7, True))

    def test_fused_alpha_direct_scene_at_two_dpis_and_rotations(self):
        from tests.test_gpu_alpha import alpha_pdf
        for dpi in (96, 192):
            self.surface.resize(64, 64, dpi)
            for rotation in (0, 90):
                with self.subTest(dpi=dpi, rotation=rotation), pymupdf.open(
                        stream=alpha_pdf(rotation), filetype="pdf") as pdf:
                    scene = vector_page_from_pymupdf(pdf[0])
                    self.assertIn("alpha-image-fusion", scene.features)
                    compiled = compile_vector_page(pdf[0])
                    self.assertTrue(compiled.supported, compiled.reason)
                    with closing(self.surface.create_rust_scene(compiled, 64, 64)) as retained:
                        scale = 96 / dpi
                        tr = (scale, 0, 0, scale, 0, 0)
                        self.surface.begin_frame(0xffffffff)
                        self.surface.draw_scene(retained, tr, reuse_groups=False)
                        actual = self.surface.read_pixels_bgra(64, 64)
                        self.surface.end_frame()
                    reference = pdf[0].get_pixmap()
                    # Sample centers away from differently filtered alpha edges.
                    for px, py in ((4, 4), (20, 20), (44, 20), (20, 44), (44, 44)):
                        p = pymupdf.Point(px, py) * pdf[0].rotation_matrix
                        x, y = int(p.x), int(p.y)
                        offset = (y * 64 + x) * 4
                        rgb = tuple(reversed(actual[offset:offset+3]))
                        expected = reference.pixel(x, y)
                        self.assertTrue(all(abs(a-b) <= 4 for a, b in zip(rgb, expected)),
                                        (x, y, rgb, expected))

    def test_nonisolated_group_interpolates_premultiplied_alpha_once(self):
        for backdrop_alpha in (0, 128, 255):
            for opacity in (0, .3, .7, 1):
                with self.subTest(alpha=backdrop_alpha, opacity=opacity):
                    self.surface.begin_frame(0x00000000)
                    self.surface.fill_rect(0, 0, 64, 64, (backdrop_alpha << 24) | 0x4080c0)
                    self.surface.begin_composite_group(0, opacity, isolated=False)
                    self.surface.begin_composite_group(1, .6)
                    self.surface.fill_rect(8, 8, 56, 56, 0xc0c04080)
                    self.surface.end_composite_group()
                    self.surface.end_composite_group()
                    actual = self.surface.read_pixels_bgra(64, 64)
                    self.surface.end_frame()
                    ad, af = backdrop_alpha / 255, 192 / 255 * .6
                    expected = []
                    for cb, cf in zip((192, 128, 64), (128, 64, 192)):
                        cb, cf = cb / 255, cf / 255
                        painted = cb * cf * ad * af + cf * af * (1-ad) + cb * ad * (1-af)
                        expected.append(round(255 * ((1-opacity)*cb*ad + opacity*painted)))
                    expected.append(round(255 * (ad + opacity*af*(1-ad))))
                    offset = (32 * 64 + 32) * 4
                    self.assertTrue(all(abs(a-b) <= 3 for a,b in
                                        zip(actual[offset:offset+4], expected)), expected)
                    outside = tuple(round(c*ad) for c in (192,128,64)) + (backdrop_alpha,)
                    self.assertEqual(tuple(actual[:4]), outside)

    def test_repeated_nested_masks_match_fresh_surfaces_after_dpi_changes(self):
        def draw(surface, phase):
            surface.begin_frame(0x80607080)
            surface.begin_composite_mask((4, 4, 60, 60), False, 0)
            surface.fill_rect(8 + phase * 5, 8, 32 + phase * 5, 52,
                              (0x40 + phase * 0x40) << 24 | 0xffffff)
            surface.end_composite_mask()
            surface.begin_composite_group(0, .7, isolated=False)
            surface.begin_composite_group(1, .6)
            surface.fill_rect(4, 12 + phase * 4, 60, 40 + phase * 4,
                              (0xc0ff4020, 0x8040ff20, 0xa04020ff)[phase])
            surface.end_composite_group()
            surface.end_composite_group()
            surface.end_clip_group()
            pixels = surface.read_pixels_bgra(64, 64)
            surface.end_frame()
            return pixels

        for dpi in (96, 144, 96):
            self.surface.resize(64, 64, dpi)
            expected = {}
            for phase in range(3):
                hwnd = self.user32.CreateWindowExW(
                    0, "STATIC", "fresh composite reference", 0, 0, 0, 64, 64,
                    None, None, None, None)
                self.assertTrue(hwnd)
                try:
                    with D2DSurface(hwnd, 64, 64, dpi) as fresh:
                        expected[phase] = draw(fresh, phase)
                finally:
                    self.user32.DestroyWindow(hwnd)
            # Alternate coverage/color/alpha to expose stale scratch pixels.
            for phase in (0, 1, 2, 0, 2, 1):
                with self.subTest(dpi=dpi, phase=phase):
                    self.assertEqual(draw(self.surface, phase), expected[phase])

    def test_replacing_sharp_jobs_keeps_each_scene_analysis_and_resources_alive(self):
        def make_scene(phase):
            path = self.surface.create_path([
                ("move", 4 + phase, 4), ("line", 58, 8 + phase),
                ("line", 54 - phase, 58), ("line", 6, 54), ("close",)])
            try:
                operations = [
                    ("composite_mask_begin", (0, 0, 64, 64), False, 0),
                    ("path", path, 0xc0ffffff, None, 1, None, None),
                    ("composite_mask_end", ()),
                    ("linear_gradient", path, (0, 0), (64, 64),
                     ((0, (0xc0ff4020, 0x8040ff20, 0xa04020ff)[phase]),
                      (1, 0xff204080)), None),
                    ("clip_group_pop", None),
                ]
                # Different index sizes and culling batches for each identity.
                operations += [("path", path, 0, None, 1, None, None)] * (128 + phase * 65)
                return self.surface.create_scene(64, 64, operations)
            finally:
                path.close()  # Retained resources must own their native data.

        for dpi in (96, 144):
            self.surface.resize(64, 64, dpi)
            for phase in (0, 1, 2, 0):
                with self.subTest(dpi=dpi, phase=phase):
                    retired, current = make_scene((phase + 1) % 3), make_scene(phase)
                    try:
                        transform = (.8, 0, 0, .8, .25, .5)
                        self.surface.begin_frame(0xff123456)
                        self.surface.draw_scene(current, transform)
                        expected = self.surface.read_pixels_bgra(64, 64)
                        self.surface.end_frame()
                        self.assertTrue(self.surface.request_sharp_scene(retired, transform))
                        self.assertTrue(self.surface.request_sharp_scene(current, transform))
                        retired.close()  # Cancelled worker may still own its analysis.
                        deadline = time.monotonic() + 10
                        while self.surface.sharp_status() in (1, 3) and time.monotonic() < deadline:
                            time.sleep(.005)
                        self.assertEqual(self.surface.sharp_status(), 2)
                        self.surface.begin_frame(0xff123456)
                        self.assertTrue(self.surface.draw_sharp_scene(current, transform))
                        actual = self.surface.read_pixels_bgra(64, 64)
                        self.surface.end_frame()
                        self.assertLess(sum(abs(a - b) for a, b in zip(actual, expected)) /
                                        len(actual), .25)
                    finally:
                        retired.close()
                        current.close()
                    self.assertEqual(self.surface.sharp_status(), 0)

    def test_worker_binds_closed_resources_and_keeps_gradient_state_separate(self):
        path = self.surface.create_path([
            ("move", 4, 4), ("line", 60, 4), ("line", 60, 60),
            ("line", 4, 60), ("close",)])
        bitmap = self.surface.create_bitmap_bgra(bytes((20, 80, 160, 192)) * 4, 2, 2)
        style = self.surface.create_stroke_style((1, 1, 1, 2, 10, .5, (1.5, .75)))
        stops = [(0, 0x804020ff), (.4, 0xc0ff4020), (1, 0xff20c080)]
        transfer = [0, .2, .8, 1]
        try:
            scene = self.surface.create_scene(64, 64, (
                ("composite_mask_begin", (0, 0, 64, 64), False, 0),
                ("linear_gradient", path, (0, 0), (64, 64), stops, None),
                ("composite_mask_end", transfer),
                ("radial_gradient", path, (32, 32), (3, -2), (30, 26), stops, None),
                ("image", bitmap, .7, (20, 0, 0, 20, 20, 20), True),
                ("path", path, None, 0xff204080, 2, None, style),
                ("clip_group_pop", None)))
        finally:
            path.close()
            bitmap.close()
            style.close()
        # Worker binding happens after submission, when original handles and
        # Python tables may already be gone. The retained scene must own both.
        stops[:] = [(0, 0), (1, 0)]
        transfer[:] = [0, 0]
        try:
            for dpi in (96, 144):
                self.surface.resize(600, 450, dpi)
                for transform in ((5, 0, 0, 5, 30.25, 20.5),
                                  (0, 5, -5, 0, 370.25, 20.5)):
                    with self.subTest(dpi=dpi, transform=transform):
                        self.surface.begin_frame(0xff123456)
                        self.surface.draw_scene(scene, transform)
                        expected = self.surface.read_pixels_bgra(600, 450)
                        self.surface.end_frame()
                        self.assertTrue(self.surface.request_sharp_scene(scene, transform))
                        # UI and worker must never mutate the same brushes.
                        for scale in (2, 3, 1):
                            self.surface.begin_frame(0xff123456)
                            self.surface.draw_scene(scene, (scale, 0, 0, scale, .5, .25))
                            self.surface.end_frame()
                        deadline = time.monotonic() + 10
                        while self.surface.sharp_status() in (1, 3) and time.monotonic() < deadline:
                            time.sleep(.005)
                        self.assertEqual(self.surface.sharp_status(), 2)
                        self.surface.begin_frame(0xff123456)
                        self.assertTrue(self.surface.draw_sharp_scene(scene, transform))
                        actual = self.surface.read_pixels_bgra(600, 450)
                        self.surface.end_frame()
                        self.assertLess(sum(abs(a - b) for a, b in zip(actual, expected)) /
                                        len(actual), .25)
                        self.surface.cancel_sharp()
        finally:
            scene.close()

    def test_nested_captures_preserve_nonuniform_translucent_backdrop(self):
        # A uniform backdrop hides shifted/cropped snapshot copies. Exercise
        # drawable offscreen sources, transparent COPY pixels, fractional crop
        # origins, non-default DPI and the endpoint opacity fast paths together.
        clip = self.surface.create_path([
            ("move", 7.25, 5.75), ("line", 43.75, 7.25),
            ("line", 48.25, 43.75), ("line", 5.75, 48.25), ("close",)])
        try:
            for dpi in (96, 120, 144, 192):
                self.surface.resize(64, 64, dpi)
                self.surface.begin_frame(0)
                self.surface.begin_composite_group(0, 1)
                for y in range(8):
                    for x in range(8):
                        color = ((x * 31 + y * 17) % 256 << 24 |
                                 (x * 37) % 256 << 16 |
                                 (y * 41) % 256 << 8 | (x * 13 + y * 23) % 256)
                        self.surface.fill_rect(x * 8, y * 8, (x + 1) * 8,
                                               (y + 1) * 8, color)
                expected = self.surface.read_pixels_bgra(64, 64)
                for opacity in (0, .7, 1):
                    with self.subTest(dpi=dpi, opacity=opacity):
                        self.surface.begin_clip_group(clip)
                        self.surface.begin_composite_mask((9.25, 11.75, 41.25, 45.75), False, 0)
                        self.surface.fill_rect(0, 0, 64, 64, 0x80ffffff)
                        self.surface.end_composite_mask()
                        self.surface.begin_composite_group(0, opacity, isolated=False)
                        self.surface.end_composite_group()
                        self.surface.end_clip_group()
                        self.surface.end_clip_group()
                        actual = self.surface.read_pixels_bgra(64, 64)
                        self.assertLessEqual(max(abs(a-b) for a,b in zip(actual, expected)), 2)
                self.surface.end_composite_group()
                self.surface.end_frame()
        finally:
            clip.close()

    def test_batched_scratch_overwrites_match_explicit_submission_boundaries(self):
        def draw(fenced):
            self.surface.begin_frame(0x80607080)
            for index in range(12):
                # Equal bitmap sizes deliberately borrow the same scratch
                # resources for different masks/colors within a single frame.
                self.surface.begin_composite_mask((0, 0, 64, 64), False, 0)
                self.surface.fill_rect(0, index * 4, 64, index * 4 + 3,
                                       (0x40 + index * 13) << 24 | 0xffffff)
                self.surface.end_composite_mask()
                self.surface.begin_composite_group(index % 15 + 1, .6)
                self.surface.fill_rect(0, 0, 64, 64,
                                       0xc0000000 | (index * 0x173965) % 0x1000000)
                self.surface.end_composite_group()
                self.surface.end_clip_group()
                if fenced:
                    self.surface.read_pixels_bgra(64, 64)
            pixels = self.surface.read_pixels_bgra(64, 64)
            self.surface.end_frame()
            return pixels

        for dpi in (96, 120, 144):
            self.surface.resize(64, 64, dpi)
            with self.subTest(dpi=dpi):
                # Warm D3D11On12 blend pipelines before comparing fenced vs batched passes.
                draw(True)
                expected = draw(True)
                self.assertEqual(draw(False), expected)
                self.assertEqual(draw(False), expected)

    def test_worker_culls_sibling_batches_without_skipping_mask_transitions(self):
        box = self.surface.create_path([
            ("move", 0, 0), ("line", 6, 0), ("line", 6, 6),
            ("line", 0, 6), ("close",)])
        operations = [("composite_mask_begin", (0, 0, 384, 96), False, 0)]
        # Build/apply runs have enough siblings to form independent cull blocks.
        # Some scopes lie wholly outside each tile; others straddle its border.
        for origin in (0, 128, 256):
            for index in range(1536):
                matrix = (1, 0, 0, 1, origin + index % 12 * 8, index // 12 * 8)
                operations.append(("path", box, 0x80ffffff, None, 1, matrix, None))
        operations.append(("composite_mask_end", ()))
        for origin in (0, 128, 256):
            for row in range(12):
                operations.append(("composite_push", 1, .7, False, True))
                for column in range(12):
                    matrix = (1, 0, 0, 1, origin + column * 8, row * 8)
                    operations.append(("path", box, 0xc04080c0, None, 1, matrix, None))
                operations.append(("composite_pop", None))
        operations.append(("clip_group_pop", None))
        scene = self.surface.create_scene(384, 128, operations)
        try:
            for dpi in (96, 144):
                self.surface.resize(64, 64, dpi)
                for transform in ((1, 0, 0, 1, 0, 0), (1.25, 0, 0, 1.25, -128, 0),
                                  (2, 0, 0, 2, -256, -32),
                                  (0, 1, -1, 0, 80, -128),
                                  (1, .25, .125, 1, -128, -24)):
                    with self.subTest(dpi=dpi, transform=transform):
                        self.surface.cancel_sharp()
                        self.surface.begin_frame(0xffffffff)
                        self.surface.draw_scene(scene, transform)
                        expected = self.surface.read_pixels_bgra(64, 64)
                        self.surface.end_frame()
                        self.surface.take_drawn_tile_backends()
                        self.assertTrue(self.surface.request_sharp_scene(scene, transform))
                        deadline = time.monotonic() + 10
                        while self.surface.sharp_status() in (1, 3) and time.monotonic() < deadline:
                            time.sleep(.005)
                        self.assertEqual(self.surface.sharp_status(), 2)
                        self.surface.begin_frame(0xffffffff)
                        self.assertTrue(self.surface.draw_sharp_scene(scene, transform))
                        backends = self.surface.take_drawn_tile_backends()
                        actual = self.surface.read_pixels_bgra(64, 64)
                        self.surface.end_frame()
                        error = [abs(a-b) for a,b in zip(actual, expected)]
                        if backends & 2:
                            is_general_affine = (transform[1] != 0 or transform[2] != 0) and (
                                transform[0] != 0 or transform[3] != 0)
                            self.assertLessEqual(max(error), 24 if is_general_affine else 8)
                            self.assertLess(self._mean_bgra_diff(actual, expected), 1.0 if is_general_affine else 0.5)
                        else:
                            self.assertLessEqual(max(error), 3)
        finally:
            self.surface.cancel_sharp()
            scene.close()
            box.close()

    def test_tile_plan_keeps_empty_copy_groups_and_nonzero_mask_transfer(self):
        box = self.surface.create_path([
            ("move", 4, 4), ("line", 60, 4), ("line", 60, 60),
            ("line", 4, 60), ("close",)])
        paint = ("path", box, 0xffd04020, None, 1, None, None)
        try:
            for knockout in (False, True):
                operations = [("composite_push", 0, 1, knockout, True), paint,
                              ("composite_push", 0, .7, False, True)]
                for dx in (-200, 200):
                    operations += [("composite_push", 1, .8, False, True),
                        ("path", box, 0xff2040c0, None, 1, (1, 0, 0, 1, dx, 0), None),
                        ("composite_pop", None)]
                operations += [("composite_pop", None), ("composite_pop", None)]
                scene = self.surface.create_scene(64, 64, operations)
                try:
                    expected = self._draw_retained_pixels(scene, (1, 0, 0, 1, 0, 0))
                    actual = self._render_sharp_operations(operations, (1, 0, 0, 1, 0, 0))
                    self.assertEqual(actual, expected, knockout)
                    center = (32 * 64 + 32) * 4
                    self.assertEqual(actual[center:center + 4],
                                     bytes((255, 255, 255, 255)) if knockout else bytes((32, 64, 208, 255)))
                finally:
                    scene.close()
            # No visible mask-building draw. TR(0)=1 still makes content visible.
            operations = [("composite_mask_begin", (0, 0, 320, 64), False, 0),
                ("path", box, 0xffffffff, None, 1, (1, 0, 0, 1, 200, 0), None),
                ("composite_mask_end", (1, 1)), paint, ("clip_group_pop", None)]
            scene = self.surface.create_scene(320, 64, operations)
            try:
                expected = self._draw_retained_pixels(scene, (1, 0, 0, 1, 0, 0))
                actual = self._render_sharp_operations(operations, (1, 0, 0, 1, 0, 0),
                                                       320, 64, read_size=(64, 64))
                self.assertEqual(actual, expected)
                center = (32 * 64 + 32) * 4
                self.assertEqual(actual[center:center + 4], bytes((32, 64, 208, 255)))
            finally:
                scene.close()
        finally:
            box.close()

    def _draw_retained_pixels(self, scene, transform, width=64, height=64):
        self.surface.begin_frame(0)
        self.surface.draw_scene(scene, transform)
        pixels = self.surface.read_pixels_bgra(width, height)
        self.surface.end_frame()
        return pixels

    def test_tile_plan_preserves_nested_origins_and_antialiasing(self):
        triangle = self.surface.create_path([
            ("move", .25, .5), ("line", 55.75, 4.25), ("line", 12.5, 42.75), ("close",)])
        wide = self.surface.create_path([
            ("move", -500, -500), ("line", 2000, -500),
            ("line", 2000, 2000), ("line", -500, 2000), ("close",)])
        operations = [("composite_push", 0, .63, False, True),
            ("path", triangle, 0xc02060a0, None, 1, (1, 0, 0, 1, 80.25, 70.5), None),
            ("composite_push", 0, .57, False, True), ("clip_group_push", wide, None),
            ("composite_push", 5, .75, False, True)]
        for dx, dy in ((95.25, 80.5), (525.25, 290.5), (1400.25, 700.5)):
            operations.append(("path", triangle, 0x90d04080, 0xc040a020, 3,
                               (1, 0, 0, 1, dx, dy), None))
        operations += [("composite_pop", None), ("clip_group_pop", None),
                       ("composite_pop", None), ("composite_pop", None)]
        try:
            for dpi in (96, 144):
                self.surface.resize(1200, 900, dpi)
                for transform in ((1, 0, 0, 1, .25, .5), (0, 1, -1, 0, 800.25, .5),
                                  (1, .15, .1, 1, -50.25, -30.5)):
                    with self.subTest(dpi=dpi, transform=transform):
                        self.surface.cancel_sharp()
                        # An identity mask protects the independent general
                        # capture route. Both sides use the same tile rasterizer.
                        reference = [("composite_mask_begin", (-1000, -1000, 4000, 4000), False, 0),
                            ("path", wide, 0xffffffff, None, 1, None, None),
                            ("composite_mask_end", ())] + operations + [("clip_group_pop", None)]
                        expected = self._render_sharp_operations(reference, transform, 1600, 900,
                                                                 read_size=(1200, 900))
                        actual = self._render_sharp_operations(operations, transform, 1600, 900,
                                                               read_size=(1200, 900))
                        self.assertEqual(len(actual), len(expected))
                        error = [abs(a-b) for a, b in zip(actual, expected)]
                        self.assertLessEqual(max(error), 3)
                        self.assertLess(sum(error) / len(error), .02)
        finally:
            triangle.close()
            wide.close()

    def _render_sharp_operations(self, operations, transform, width=64, height=64, *, read_size=None):
        scene = self.surface.create_scene(width, height, operations)
        try:
            self.assertTrue(self.surface.request_sharp_scene(scene, transform))
            deadline = time.monotonic() + 15
            while self.surface.sharp_status() in (1, 3) and time.monotonic() < deadline:
                time.sleep(.002)
            self.assertEqual(self.surface.sharp_status(), 2)
            self.surface.begin_frame(0)
            self.assertTrue(self.surface.draw_sharp_scene(scene, transform))
            pixels = self.surface.read_pixels_bgra(*(read_size or (width, height)))
            self.surface.end_frame()
            return pixels
        finally:
            self.surface.cancel_sharp()
            scene.close()

    def test_mask_storage_plan_preserves_backdrop_and_nested_blends(self):
        box = self.surface.create_path([
            ("move", 4.25, 3.75), ("line", 59, 6), ("line", 56, 60),
            ("line", 3, 55), ("close",)])
        def paint(color):
            return ("path", box, color, None, 1, None, None)
        bitmap = self.surface.create_bitmap_bgra(
            bytes((32, 64, 96, 128, 24, 48, 72, 96, 0, 0, 0, 0, 80, 40, 20, 160)), 2, 2)
        try:
            for dpi in (96, 144):
                self.surface.resize(64, 64, dpi)
                for luminosity, transfer in ((False, ()), (False, (1, .25, 0)), (True, (0, .2, 1))):
                    for context in ("normal", "copy", "mask-build", "nonisolated-child", "partial-opacity", "image"):
                        before = [("composite_push", 0, .73, context == "copy", True),
                                  paint(0x804080c0)]
                        after = [("composite_pop", None)]
                        if context == "mask-build":
                            before = [("composite_mask_begin", (0, 0, 64, 64), False, 0)] + before
                            after += [("composite_mask_end", (0, .1, 1)), paint(0xff204080), ("clip_group_pop", None)]
                        operations = before + [
                            ("composite_mask_begin", (2.25, 1.75, 61, 62), luminosity, 0),
                            ("linear_gradient", box, (0, 0), (64, 64), ((0, 0x304020ff), (1, 0xf0e0b050)), None),
                            ("composite_mask_end", transfer),
                            ("composite_push", 0, .6 if context == "partial-opacity" else 1, False,
                             context != "nonisolated-child"),
                            paint(0x9040c080), ("composite_push", 1, .7, False, True),
                            paint(0xc0c05030), ("composite_pop", None),
                            ("composite_pop", None), ("clip_group_pop", None),
                            paint(0x503050e0)] + after
                        if context == "image":
                            start = len(before) + 3
                            operations[start:start + 6] = [
                                ("image", bitmap, .73, (50, 0, 0, 50, 5, 5), True)]
                        scene = self.surface.create_scene(64, 64, operations)
                        try:
                            for transform in ((1, 0, 0, 1, .25, .5), (0, 1, -1, 0, 63.25, .5)):
                                with self.subTest(dpi=dpi, context=context, luminosity=luminosity,
                                                  transfer=transfer, transform=transform):
                                    expected = self._draw_retained_pixels(scene, transform)
                                    actual = self._render_sharp_operations(operations, transform)
                                    delta = [abs(a-b) for a,b in zip(actual, expected)]
                                    # The unchanged tiled renderer differs from
                                    # direct replay by up to 8 at fractional
                                    # HiDPI mask edges in these source scenes.
                                    self.assertLessEqual(max(delta), 8)
                                    self.assertLess(sum(delta)/len(delta), .25)
                        finally:
                            scene.close()
        finally:
            bitmap.close()
            box.close()

    def test_sibling_masked_images_keep_generated_mask_before_pool_overwrite(self):
        images = [self.surface.create_bitmap_bgra(bytes(pixel) * 16, 4, 4)
                  for pixel in ((30, 80, 180, 255), (160, 60, 20, 255))]
        masks = [self.surface.create_bitmap_bgra(bytes((a, a, a, 255)) * 16, 4, 4)
                 for a in (48, 224)]
        operations = []
        for i in range(16):
            operations += [
                ("composite_mask_begin", (0, 0, 64, 64), True, 0),
                ("image", masks[i % 2], 1, (64, 0, 0, 64, 0, 0), False),
                ("composite_mask_end", ()),
                ("image", images[i % 2], .7, (32, 0, 0, 32, (i % 4) * 8, (i // 4) * 8), False),
                ("clip_group_pop", None)]
        scene = self.surface.create_scene(64, 64, operations)
        try:
            for dpi in (96, 144):
                self.surface.resize(64, 64, dpi)
                transform = (1, 0, 0, 1, .25, .5)
                expected = self._draw_retained_pixels(scene, transform)
                actual = self._render_sharp_operations(operations, transform)
                delta = [abs(a-b) for a,b in zip(actual, expected)]
                self.assertLessEqual(max(delta), 3)
                self.assertLess(sum(delta)/len(delta), .25)
        finally:
            scene.close()
            for bitmap in images + masks:
                bitmap.close()

    def test_empty_native_layers_preserve_nested_state(self):
        clip = self.surface.create_path([
            ("move", 7.25, 5.75), ("line", 45.75, 8.25),
            ("line", 49.25, 45.75), ("line", 5.75, 49.25), ("close",)])
        paint = self.surface.create_path([
            ("move", 2, 2), ("line", 58, 2), ("line", 58, 58),
            ("line", 2, 58), ("close",)])

        def path(color):
            return ("path", paint, color, None, 1, None, None)

        # These layers contain no draw. Distinct transforms and zero opacity
        # expose a leaked transform or an accidental pop of the enclosing clip.
        empty = [("clip_push", clip, (.8, .2, -.1, 1, 3, 4)),
                 ("clip_pop", None),
                 ("rect_clip_push", None, (1, 0, 0, 1, 17, 9), (0, 0, 3, 5)),
                 ("rect_clip_pop", None),
                 ("group_push", 0), ("clip_push", clip, None),
                 ("clip_pop", None), ("group_pop", None)]
        try:
            for dpi in (96, 144):
                self.surface.resize(64, 64, dpi)
                for context in ("normal", "copy", "nonisolated", "mask"):
                    before = [("composite_push", 0, .73, context == "copy",
                               context != "nonisolated"), path(0x804080c0),
                              ("clip_push", clip, None), path(0x9050c080)]
                    after = [path(0xb0c06030), ("clip_pop", None),
                             path(0x704060c0), ("composite_pop", None)]
                    if context == "mask":
                        before = [("composite_mask_begin", (0, 0, 64, 64), False, 0)] + before
                        after += [("composite_mask_end", tuple(
                            0.0 if index < 128 else 1.0 for index in range(256))),
                                  path(0xffff8020), ("clip_group_pop", None)]
                    for transform in ((1, 0, 0, 1, .25, .5),
                                      (0, 1, -1, 0, 63.25, .5),
                                      (-1, 0, 0, 1, 63.25, .5),
                                      (1, .2, .1, 1, -3.25, -4.5)):
                        with self.subTest(dpi=dpi, context=context, transform=transform):
                            expected = self._render_sharp_operations(before + after, transform)
                            actual = self._render_sharp_operations(before + empty * 8 + after, transform)
                            self.assertEqual(actual, expected)
        finally:
            clip.close()
            paint.close()

    def test_direct_clip_geometry_maps_bitmap_source_across_tiles(self):
        clip = self.surface.create_path([
            ("move", 42.25, 7.5), ("line", 556.75, 12.25),
            ("line", 558.25, 87.75), ("line", 44.25, 93.5), ("close",)])
        paint = self.surface.create_path([
            ("move", 0, 0), ("line", 600, 0), ("line", 600, 100),
            ("line", 0, 100), ("close",)])
        image = self.surface.create_bitmap_bgra(bytes([
            0x20, 0x40, 0xc0, 0xff, 0xc0, 0x80, 0x20, 0xff,
            0x40, 0xa0, 0x60, 0xff, 0xa0, 0x20, 0x80, 0xff]), 2, 2, 8)
        try:
            for dpi in (96, 144):
                self.surface.resize(600, 100, dpi)
                for transform in ((1, 0, 0, 1, .25, .5),
                                  (-1, 0, 0, 1, 599.25, .5),
                                  (1, .025, .1, 1, -3.25, -4.5)):
                    operations = []
                    for phase in range(4):
                        operations += [
                            ("composite_push", 0, .63, False, True),
                            ("clip_group_push", clip, (1, .01, -.02, 1, phase * .25, .5)),
                            ("composite_push", 1, .7, False, True),
                            ("image", image, .83, (600, 0, 0, 100, 0, 0), False),
                            ("composite_pop", None),
                            ("path", paint, 0x404080c0, None, 1, None, None),
                            ("clip_group_pop", None), ("composite_pop", None)]
                    reference = []
                    for operation in operations:
                        reference.append(operation)
                        if operation[0] == "composite_push" and operation[1] == 0:
                            # Keep the independent mask-based composition route.
                            reference.append(("path", paint, 0, None, 1, None, None))
                    with self.subTest(dpi=dpi, transform=transform):
                        expected = self._render_sharp_operations(reference, transform, 600, 100)
                        actual = self._render_sharp_operations(operations, transform, 600, 100)
                        self.assertTrue(any(value != 255 for value in expected))
                        # Four translucent overlaps accumulate UNORM8 rounding.
                        # The old mask-based fusion differs by up to 4 here;
                        # direct coverage adds at most two more channel steps.
                        self.assertLessEqual(max(abs(a-b) for a, b in zip(actual, expected)), 6)
        finally:
            image.close()
            paint.close()
            clip.close()

    def test_isolated_group_clip_fusion_matches_general_worker(self):
        clip = self.surface.create_path([
            ("move", 7.25, 5.75), ("line", 43.75, 7.25),
            ("line", 48.25, 43.75), ("line", 5.75, 48.25), ("close",)])
        outer = self.surface.create_path([
            ("move", -20, -20), ("line", 100, -20),
            ("line", 100, 100), ("line", -20, 100), ("close",)])
        paint = self.surface.create_path([
            ("move", 2, 2), ("line", 58, 2), ("line", 58, 58),
            ("line", 2, 58), ("close",)])
        dot = self.surface.create_path([
            ("move", 0, 0), ("line", 4, 0), ("line", 4, 4),
            ("line", 0, 4), ("close",)])
        wide = self.surface.create_path([
            ("move", -500, -500), ("line", 0, -500), ("line", 500, -500),
            ("line", 500, 500), ("line", -500, 500), ("close",)])
        full_rect = self.surface.create_path([
            ("move", -500, -500), ("line", 500, -500),
            ("line", 500, 500), ("line", -500, 500), ("close",)])

        def path(resource, color):
            return ("path", resource, color, None, 1, None, None)

        def render(operations, transform):
            scene = self.surface.create_scene(64, 64, operations)
            try:
                self.assertTrue(self.surface.request_sharp_scene(scene, transform))
                deadline = time.monotonic() + 15
                while self.surface.sharp_status() in (1, 3) and time.monotonic() < deadline:
                    time.sleep(.002)
                self.assertEqual(self.surface.sharp_status(), 2)
                self.surface.begin_frame(0)
                self.assertTrue(self.surface.draw_sharp_scene(scene, transform))
                pixels = self.surface.read_pixels_bgra(64, 64)
                self.surface.end_frame()
                return pixels
            finally:
                self.surface.cancel_sharp()
                scene.close()

        try:
            for dpi in (96, 144):
                self.surface.resize(64, 64, dpi)
                for opacity in (0, .58, 1):
                    for kind in ("eligible", "copy_parent", "nonisolated", "sibling",
                                 "nested", "knockout_group", "blended_group", "mask_build",
                                 "repeated", "full_rectangle"):
                        operations = [
                            ("composite_push", 0, 1, kind == "copy_parent", True),
                            path(paint, 0x804080c0)]
                        if kind != "copy_parent":
                            operations.append(("clip_group_push", outer, None))
                        target_start = len(operations)
                        operations.append(("composite_push", 5 if kind == "blended_group" else 0,
                                           opacity, kind == "knockout_group", kind != "nonisolated"))
                        if kind == "sibling":
                            operations.append(path(dot, 0xff00a060))
                        child_clip = wide if kind == "repeated" else full_rect if kind == "full_rectangle" else clip
                        operations.append(("clip_group_push", child_clip, None))
                        if kind == "nested":
                            operations.extend((("composite_push", 0, .7, False, True),
                                               ("clip_group_push", clip, (.9, .1, -.05, 1, 2, 3))))
                        operations.extend((
                            ("composite_push", 1, .6, False, True), path(paint, 0xc0c04080),
                            ("composite_pop", None),
                            ("composite_mask_begin", (9, 9, 50, 50), False, 0),
                            path(paint, 0x80ffffff), ("composite_mask_end", ()),
                            path(paint, 0x8060c020), ("clip_group_pop", None)))
                        if kind == "nested":
                            operations.extend((("clip_group_pop", None), ("composite_pop", None)))
                        operations.extend((("clip_group_pop", None), ("composite_pop", None)))
                        if kind == "repeated":
                            target = list(operations[target_start:])
                            for phase in range(3):
                                if phase:
                                    operations.extend(target)
                                # A following full-size blend can overwrite the
                                # same scratch dimensions before its next Flush.
                                operations.extend((("composite_push", 3, .7, False, True),
                                    path(paint, (0x90c04080, 0xa040c080, 0x806080c0)[phase]),
                                    ("composite_pop", None)))
                        if kind != "copy_parent":
                            operations.append(("clip_group_pop", None))
                        operations.append(("composite_pop", None))
                        if kind == "mask_build":
                            operations = [("composite_mask_begin", (0, 0, 64, 64), True, 0)] + operations
                            operations.extend((("composite_mask_end", tuple(
                                0.0 if index < 128 else 1.0 for index in range(256))),
                                path(paint, 0xffff8020), ("clip_group_pop", None)))
                        reference = []
                        for operation in operations:
                            reference.append(operation)
                            if (operation[0] == "composite_push" and operation[1] == 0
                                    and not operation[3] and operation[4]):
                                # A transparent source-over sibling preserves the
                                # pixels but selects the independent general route.
                                reference.append(path(clip, 0))
                        for transform in ((1, 0, 0, 1, .25, .5), (0, 1, -1, 0, 63.25, .5),
                                          (-1, 0, 0, 1, 63.25, .5),
                                          (1, .2, .1, 1, -3.25, -4.5)):
                            with self.subTest(dpi=dpi, opacity=opacity, kind=kind, transform=transform):
                                expected = render(reference, transform)
                                actual = render(operations, transform)
                                error = [abs(a-b) for a, b in zip(actual, expected)]
                                # Three overlapping captures can accumulate one
                                # extra UNORM8 step across GPU implementations.
                                limit = 4 if kind == "repeated" else 3
                                self.assertLessEqual(max(error), limit, self.surface.info)
                                self.assertLess(sum(error) / len(error), .25, self.surface.info)
        finally:
            for resource in (clip, outer, paint, dot, wide, full_rect):
                resource.close()

    def test_worker_keeps_live_mask_inputs_with_many_surface_sizes(self):
        cover = self.surface.create_path([
            ("move", -2000, -2000), ("line", 4000, -2000),
            ("line", 4000, 4000), ("line", -2000, 4000), ("close",)])
        def paint(argb):
            return ("path", cover, argb, None, 1, None, None)
        operations = [paint(0x80607080)]
        for phase in range(3):
            for index in range(72):
                left = (index * 17 + phase * 23) % 470 + 4
                top = (index * 11 + phase * 13) % 75 + 4
                width, height = 8 + index, 7 + index % 29
                area = (left, top, left + width, top + height)
                inner = (left + 1, top + 1, left + width - 1, top + height - 1)
                # Keep the raw outer mask live while the inner mask is generated.
                operations += [("composite_mask_begin", area, False, 0),
                    paint((0x40 + index % 160) << 24 | 0xffffff),
                    ("composite_mask_end", ()),
                    ("composite_mask_begin", inner, False, 0), paint(0xa0ffffff),
                    ("composite_mask_end", (0, .15, .9, 1)),
                    ("composite_push", 1 + index % 15, .6, False, True),
                    paint((0x80 + phase * 16) << 24 | ((index + phase * 7) * 0x173965) % 0x1000000),
                    ("composite_pop", None), ("clip_group_pop", None),
                    ("clip_group_pop", None)]
        try:
            for dpi in (96, 192, 96):
                self.surface.resize(600, 140, dpi)
                with self.subTest(dpi=dpi):
                    scene = self.surface.create_scene(600, 140, operations)
                    try:
                        scale = 96 / dpi  # Keep coverage on whole physical pixels.
                        transform = (scale, 0, 0, scale, 0, 0)
                        expected = self._draw_retained_pixels(scene, transform, 600, 140)
                        self.surface.take_drawn_tile_backends()
                        actual = self._render_sharp_operations(operations, transform, 600, 140)
                        backends = self.surface.take_drawn_tile_backends()
                        if backends & 2:
                            error = [abs(a - b) for a, b in zip(actual, expected)]
                            self.assertLessEqual(max(error), 24)
                            self.assertLess(self._mean_bgra_diff(actual, expected), 0.5)
                        else:
                            self.assertEqual(actual, expected)
                    finally:
                        scene.close()
        finally:
            cover.close()

    def test_mask_interpolation_preserves_unorm_intermediate_rounding(self):
        # The legacy graph rounds inside/outside premultiplied RGBA to UNORM8
        # separately. A fused float lerp must preserve those intermediate steps,
        # including colored alpha masks, transparent backdrops and endpoints.
        def center():
            pixels = self.surface.read_pixels_bgra(64, 64)
            return pixels[(32 * 64 + 32) * 4:(32 * 64 + 32) * 4 + 4]

        for dpi in (96, 120, 144):
            self.surface.resize(64, 64, dpi)
            for backdrop_alpha in (0, 128, 255):
                background = backdrop_alpha << 24 | 0x4080c0
                for source_alpha in (0, 85, 192, 255):
                    color = source_alpha << 24 | 0xc04080
                    self.surface.begin_frame(background)
                    backdrop = center()
                    self.surface.fill_rect(0, 0, 64, 64, color)
                    painted = center()
                    self.surface.end_frame()
                    for coverage in (0, 1, 63, 127, 191, 254, 255):
                        with self.subTest(dpi=dpi, backdrop=backdrop_alpha,
                                          source=source_alpha, mask=coverage):
                            self.surface.begin_frame(background)
                            self.surface.begin_composite_mask((0, 0, 64, 64), False, 0)
                            self.surface.fill_rect(0, 0, 64, 64,
                                                   coverage << 24 | 0x206040)
                            self.surface.end_composite_mask()
                            self.surface.fill_rect(0, 0, 64, 64, color)
                            self.surface.end_clip_group()
                            actual = center()
                            self.surface.end_frame()
                            expected = bytes(min(255,
                                round(b * (255-coverage) / 255) +
                                round(r * coverage / 255))
                                for b, r in zip(backdrop, painted))
                            self.assertEqual(actual, expected)

    def test_covering_rectangle_clip_matches_original_capture_with_nested_effects(self):
        fast = self.surface.create_path([
            ("move", -128, -128), ("line", 256, -128), ("line", 256, 256),
            ("line", -128, 256), ("close",)])
        # An extra collinear vertex keeps the identical region on the general
        # path/capture route, providing an independent scheduling reference.
        general = self.surface.create_path([
            ("move", -128, -128), ("line", 64, -128), ("line", 256, -128),
            ("line", 256, 256), ("line", -128, 256), ("close",)])
        hole = self.surface.create_path([
            ("move", -128, -128), ("line", 256, -128), ("line", 256, 256),
            ("line", -128, 256), ("close",),
            ("move", 8, 8), ("line", 48, 8), ("line", 48, 48),
            ("line", 8, 48), ("close",)], even_odd=True)

        def draw(path, transform, knockout):
            self.surface.begin_frame(0)
            self.surface.begin_composite_group(0, 1, knockout=knockout)
            self.surface.fill_rect(0, 0, 64, 64, 0x804080c0)
            self.surface.set_transform(*transform)
            self.surface.begin_clip_group(path)
            self.surface.set_transform(1, 0, 0, 1, 0, 0)
            self.surface.begin_composite_mask((4, 4, 60, 60), False, 0)
            self.surface.fill_rect(0, 0, 64, 64, 0xc0ffffff)
            self.surface.end_composite_mask()
            self.surface.begin_composite_group(1, .6)
            self.surface.fill_rect(0, 0, 64, 64, 0xc0c04080)
            self.surface.end_composite_group()
            self.surface.end_clip_group()
            self.surface.end_clip_group()
            self.surface.set_transform(1, 0, 0, 1, 0, 0)
            self.surface.fill_rect(0, 0, 4, 64, 0x8000ff00)
            self.surface.end_composite_group()
            result = self.surface.read_pixels_bgra(64, 64)
            self.surface.end_frame()
            return result

        try:
            for dpi in (96, 120, 144):
                self.surface.resize(64, 64, dpi)
                for transform in ((1, 0, 0, 1, 0, 0), (0, 1, -1, 0, 64, 0),
                                  (-1, 0, 0, 1, 64, 0), (1, .2, .1, 1, 0, 0)):
                    for knockout in (False, True):
                        with self.subTest(dpi=dpi, transform=transform, knockout=knockout):
                            reference = draw(general, transform, knockout)
                            self.assertEqual(draw(fast, transform, knockout), reference)
                # A large bounding box alone cannot prove full coverage: this
                # even-odd path has a hole that must retain the backdrop.
                actual = draw(hole, (1, 0, 0, 1, 0, 0), False)
                offset = (24 * 64 + 24) * 4
                self.assertEqual(tuple(actual[offset:offset+4]), (96, 64, 32, 128))
        finally:
            for path in (fast, general, hole):
                path.close()

    def test_dx12_root_scope_penetration_clip_push_gradients_and_multipass(self):
        surface = self.surface
        dll = Path(__file__).resolve().parents[1] / "native/bin/leaflet_dx12_experiment.dll"
        if not dll.is_file() or surface.info.driver != "hardware":
            self.skipTest("DX12 hardware experiment DLL required")
        policy = os.environ.get("LEAFLET_DX12_TILES")
        if policy == "0":
            self.skipTest("DX12 tiles disabled")
        box = surface.create_path((("move", 6, 6), ("line", 58, 6), ("line", 58, 58),
                                   ("line", 6, 58), ("close",)))
        clip = surface.create_path((("move", 10, 10), ("line", 54, 10), ("line", 54, 54),
                                    ("line", 10, 54), ("close",)))
        sep = surface.create_path((("move", 0, 32), ("line", 64, 32)))
        try:
            clip_block = [
                ("clip_push", clip, None),
                ("path", box, 0x802060c0, None, 0, None, None),
                ("clip_pop", None),
            ] * 40
            # Wrapped inside root composite_push + separated by unsupported stroke => 2 DX12 passes + D2D separator.
            draws = [
                ("composite_push", 0, 1.0, False, True),
                *clip_block,
                ("path", sep, None, 0xffd02020, 4, None, None),
                *clip_block,
                ("composite_pop", None),
            ]
            self._check_vector_pass_pixels(draws, (1, 2, 3) if policy not in ("1", "prefer") else (2, 3))
        finally:
            sep.close()
            clip.close()
            box.close()

    def test_dx12_high_dpi_zoom_keeps_visible_stroke_on_gpu(self):
        s = self.surface
        if s.info.driver != "hardware" or os.environ.get("LEAFLET_DX12_TILES") in ("0", "auto"):
            self.skipTest("DX12 hardware required")
        with closing(s.create_path((("move", 0, 0), ("line", .5, 0),
                                    ("line", .5, .5), ("line", 0, .5), ("close",)))) as path:
            draws = [("path", path, 0xff000000, None, 0, None, None)]
            with closing(s.create_scene(64, 64, draws)) as scene:
                for scale in (64, 80, 96, 64):
                    s.begin_frame(0xffffffff)
                    try:
                        s.draw_scene(scene, (scale, 0, 0, scale, 0, 0), reuse_groups=False)
                        pixels = s.read_pixels_bgra(64, 64)
                    finally:
                        s.end_frame()
                    self.assertEqual(s.take_drawn_tile_backends(), 2)
                    self.assertEqual(pixels[4 * (16 * 64 + 16)], 0)
                    self.assertEqual(pixels[4 * (56 * 64 + 56)], 255)

    def test_dx12_motion_lod_keeps_lines_and_restores_full_detail(self):
        from pdfeditor.d2d_backend import _Transform

        s = self.surface
        if s.info.driver != "hardware" or os.environ.get("LEAFLET_DX12_TILES") == "0":
            self.skipTest("DX12 hardware required")

        def rect(x, y, w, h):
            return s.create_path((("move", x, y), ("line", x+w, y), ("line", x+w, y+h),
                                  ("line", x, y+h), ("close",)))

        paths = [rect(x+.1, y+.1, .4, .4) for x in range(2, 42, 2) for y in range(2, 42, 2)]
        paths += [rect(50, 2, .3, 50), rect(55, 8, 6, 6)]
        draws = [("path", path, 0xff000000, None, 0, None, None) for path in paths]

        def draw(level, scale=1):
            transform = _Transform(scale, 0, 0, scale, 0, 0)
            s.begin_frame(0xffffffff)
            try:
                result = s._library.spdf_d2d_draw_scene_motion(
                    s._handle, scene._handle, ctypes.byref(transform), level)
                self.assertEqual(result, 0)
                return bytes(s.read_pixels_bgra(64, 64))
            finally:
                s.end_frame()

        with closing(s.create_scene(64, 64, draws)) as scene:
            fast = draw(2)
            exact = draw(0)
            if s.take_drawn_tile_backends() != 2:
                self.skipTest("Direct DX12 presentation unavailable")
            self.assertNotEqual(fast, exact)
            self.assertEqual(fast[200::256], exact[200::256])
            self.assertEqual(draw(1), exact)
            self.assertEqual(draw(0), exact)
            self.assertEqual(draw(2, 2), draw(0, 2))

    def test_dx12_compact_binning_handles_over_8000_fills_and_frees_vram(self):
        from tests.test_d2d_backend import D2DSurface
        library = Path(__file__).resolve().parents[1] / "native/bin/spdf_d2d_renderer.dll"
        dll = Path(__file__).resolve().parents[1] / "native/bin/leaflet_dx12_experiment.dll"
        if not dll.is_file() or self.surface.info.driver != "hardware":
            self.skipTest("DX12 hardware experiment DLL required")
        if os.environ.get("LEAFLET_DX12_TILES") == "0":
            self.skipTest("DX12 tiles disabled")
        dx12 = ctypes.CDLL(str(dll))
        dx12.leaflet_dx12_vram_bytes.restype = ctypes.c_uint64
        baseline_vram = dx12.leaflet_dx12_vram_bytes()
        user32 = ctypes.WinDLL("user32", use_last_error=True)
        user32.CreateWindowExW.argtypes = [
            ctypes.c_uint32, ctypes.c_wchar_p, ctypes.c_wchar_p, ctypes.c_uint32,
            ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
            ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p,
        ]
        user32.CreateWindowExW.restype = ctypes.c_void_p
        user32.DestroyWindow.argtypes = [ctypes.c_void_p]
        user32.DestroyWindow.restype = ctypes.c_int
        hwnd = user32.CreateWindowExW(
            0, "STATIC", "sPDF DX12 VRAM Test", 0, 0, 0, 256, 256, None, None, None, None)
        self.assertTrue(hwnd)
        try:
            with D2DSurface(hwnd, 256, 256, path=library) as surface:
                path = surface.create_path((("move", 8, 8), ("line", 248, 8), ("line", 248, 248),
                                            ("line", 8, 248), ("close",)))
                try:
                    draws = [("path", path, 0x402080e0, None, 0, None, None)] * 8500
                    transform = (1, 0, 0, 1, 0, 0)
                    with closing(surface.create_scene(256, 256, draws)) as retained:
                        surface.begin_frame(0xffffffff)
                        surface.draw_scene(retained, transform)
                        reference = surface.read_pixels_bgra(256, 256)
                        surface.end_frame()
                        surface.take_drawn_tile_backends()
                        self.assertTrue(surface.request_sharp_scene(retained, transform))
                        deadline = time.monotonic() + 125  # Allow slow software adapters to finish the same 8500 fills.
                        status = surface.sharp_status()
                        while status in (1, 3) and time.monotonic() < deadline:
                            time.sleep(.005)
                            status = surface.sharp_status()
                        self.assertEqual(status, 2)
                        surface.begin_frame(0xffffffff)
                        self.assertTrue(surface.draw_sharp_scene(retained, transform))
                        backends = surface.take_drawn_tile_backends()
                        actual = surface.read_pixels_bgra(256, 256)
                        surface.end_frame()
                        if backends & 2:
                            self.assertGreater(dx12.leaflet_dx12_vram_bytes(), baseline_vram)
                        if os.environ.get("LEAFLET_DX12_TILES") in ("1", "prefer"):
                            self.assertIn(backends, (2, 3))
                        else:
                            self.assertIn(backends, (1, 2, 3))
                        sample = (128 * 256 + 128) * 4
                        self.assertLessEqual(
                            max(abs(a - b) for a, b in zip(actual[sample:sample + 4], reference[sample:sample + 4])),
                            2,
                        )
                finally:
                    path.close()
            deadline = time.monotonic() + 2
            while dx12.leaflet_dx12_vram_bytes() != baseline_vram and time.monotonic() < deadline:
                time.sleep(.01)
            self.assertEqual(dx12.leaflet_dx12_vram_bytes(), baseline_vram)
        finally:
            user32.DestroyWindow(hwnd)

    def _mean_bgra_diff(self, actual, reference):
        total = 0
        for a, b in zip(actual, reference):
            total += abs(a - b)
        return total / max(1, len(actual))

    def test_dx12_stage3_spatial_grid_and_analytic_aa_on_giant_paths(self):
        surface = self.surface
        dll = Path(__file__).resolve().parents[1] / "native/bin/leaflet_dx12_experiment.dll"
        if not dll.is_file() or surface.info.driver != "hardware":
            self.skipTest("DX12 hardware experiment DLL required")
        policy = os.environ.get("LEAFLET_DX12_TILES")
        if policy == "0":
            self.skipTest("DX12 tiles disabled")

        # Build a dense multi-subpath compound geometry (>2,000 segments) exceeding the old 256 cap.
        commands = []
        for gy in range(12):
            for gx in range(12):
                x0 = 4.0 + gx * 4.5
                y0 = 4.0 + gy * 4.5
                # Outer slanted diamond (4 edges) + inner cutout diamond (4 edges) = 10 commands/cell -> 1440 cmds (~1152 edges).
                commands.extend([
                    ("move", x0 + 2.0, y0),
                    ("line", x0 + 4.0, y0 + 2.0),
                    ("line", x0 + 2.0, y0 + 4.0),
                    ("line", x0, y0 + 2.0),
                    ("close",),
                    ("move", x0 + 2.0, y0 + 0.8),
                    ("line", x0 + 1.0, y0 + 2.0),
                    ("line", x0 + 2.0, y0 + 3.2),
                    ("line", x0 + 3.0, y0 + 2.0),
                    ("close",),
                ])
        # Add cubic contours to push total commands well past 2,000 segments.
        for i in range(260):
            y = 4.0 + (i % 56)
            commands.extend([
                ("move", 4.0, y),
                ("cubic", 20.0, y + 0.4, 40.0, y - 0.4, 60.0, y),
                ("line", 60.0, y + 0.5),
                ("line", 4.0, y + 0.5),
                ("close",),
            ])

        for even_odd in (False, True):
            with self.subTest(even_odd=even_odd):
                giant = surface.create_path(commands, even_odd=even_odd)
                try:
                    draws = [("path", giant, 0x302060c0, None, 0, None, None)] * 70
                    transform = (1, 0, 0, 1, 0, 0)
                    reference = None
                    warm_deadline = time.monotonic() + 3.0
                    while True:
                        with closing(surface.create_scene(64, 64, draws)) as retained:
                            if reference is None:
                                surface.begin_frame(0xffffffff)
                                surface.draw_scene(retained, transform)
                                reference = surface.read_pixels_bgra(64, 64)
                                surface.end_frame()
                            surface.take_drawn_tile_backends()
                            self.assertTrue(surface.request_sharp_scene(retained, transform))
                            deadline = time.monotonic() + 15
                            status = surface.sharp_status()
                            while status in (1, 3) and time.monotonic() < deadline:
                                time.sleep(.005)
                                status = surface.sharp_status()
                            self.assertEqual(status, 2)
                            surface.begin_frame(0xffffffff)
                            self.assertTrue(surface.draw_sharp_scene(retained, transform))
                            backends = surface.take_drawn_tile_backends()
                            actual = surface.read_pixels_bgra(64, 64)
                            surface.end_frame()
                        if policy in ("1", "prefer") and backends == 1 and time.monotonic() < warm_deadline:
                            time.sleep(.15)
                            continue
                        break
                    expected = (2,) if policy in ("1", "prefer") else (1, 2)
                    self.assertIn(backends, expected)
                    self.assertLess(self._mean_bgra_diff(actual, reference), 2.5)
                finally:
                    giant.close()

    def test_dx12_stage4_pure_dx12_strokes_bitmaps_blends_and_alpha_mask(self):
        surface = self.surface
        dll = Path(__file__).resolve().parents[1] / "native/bin/leaflet_dx12_experiment.dll"
        if not dll.is_file() or surface.info.driver != "hardware":
            self.skipTest("DX12 hardware experiment DLL required")
        policy = os.environ.get("LEAFLET_DX12_TILES")
        if policy == "0":
            self.skipTest("DX12 tiles disabled")

        stroke_style = surface.create_stroke_style((1, 1, 1, 1, 4.0, 0.0, (4.0, 2.0)))
        line_path = surface.create_path((("move", 6, 12), ("cubic", 22, 4, 42, 20, 58, 12)))
        box_path = surface.create_path((("move", 8, 8), ("line", 56, 8), ("line", 56, 56), ("line", 8, 56), ("close",)))
        w, h = 16, 16
        pixels = bytearray()
        for y in range(h):
            for x in range(w):
                pixels.extend((int(x * 16), int(y * 16), 200, 255))
        opaque_bm = surface.create_bitmap_bgra(pixels, w, h)
        translucent_bm = surface.create_bitmap_bgra(
            bytes([v // 2 if i % 4 != 3 else 128 for i, v in enumerate(pixels)]), w, h)
        try:
            block = [
                ("composite_mask_begin", (4, 4, 60, 60), False, 0),
                ("path", box_path, 0xd0ffffff, None, 0, None, None),
                ("composite_mask_end", (0.0, 0.5, 1.0)),
                ("group_push", 0.85),
                ("image", opaque_bm, 1.0, (24, 0, 0, 24, 8, 8), True),
                ("image", translucent_bm, 0.75, (20, 4, -4, 20, 22, 20), True),
                ("path", line_path, None, 0xffd03020, 3.0, None, stroke_style),
                ("group_pop", None),
                ("composite_push", 12, 0.8, False, True),
                ("path", box_path, 0xc030b050, None, 0, None, None),
                ("composite_pop", None),
                ("composite_push", 13, 0.8, False, True),
                ("path", box_path, 0xc03050d0, None, 0, None, None),
                ("composite_pop", None),
                ("composite_push", 14, 0.8, False, True),
                ("path", box_path, 0xc0d09020, None, 0, None, None),
                ("composite_pop", None),
                ("composite_push", 15, 0.8, False, True),
                ("path", box_path, 0xc09040b0, None, 0, None, None),
                ("composite_pop", None),
                ("clip_group_pop", None),
            ]
            # Repeat enough times to exceed DX12_MIN_FILLS=64 under default policy.
            draws = [("path", box_path, 0xffe0e8f0, None, 0, None, None)] + block * 10
            transform = (1, 0, 0, 1, 0, 0)
            reference = None
            warm_deadline = time.monotonic() + 3.0
            while True:
                with closing(surface.create_scene(64, 64, draws)) as retained:
                    if reference is None:
                        surface.begin_frame(0xffffffff)
                        surface.draw_scene(retained, transform)
                        reference = surface.read_pixels_bgra(64, 64)
                        surface.end_frame()
                    surface.take_drawn_tile_backends()
                    self.assertTrue(surface.request_sharp_scene(retained, transform))
                    deadline = time.monotonic() + 15
                    status = surface.sharp_status()
                    while status in (1, 3) and time.monotonic() < deadline:
                        time.sleep(.005)
                        status = surface.sharp_status()
                    self.assertEqual(status, 2)
                    surface.begin_frame(0xffffffff)
                    self.assertTrue(surface.draw_sharp_scene(retained, transform))
                    backends = surface.take_drawn_tile_backends()
                    actual = surface.read_pixels_bgra(64, 64)
                    surface.end_frame()
                if policy in ("1", "prefer") and backends == 1 and time.monotonic() < warm_deadline:
                    time.sleep(.15)
                    continue
                break
            expected = (2,) if policy in ("1", "prefer") else (1, 2)
            self.assertIn(backends, expected)
            self.assertLess(self._mean_bgra_diff(actual, reference), 2.0)
        finally:
            translucent_bm.close()
            opaque_bm.close()
            box_path.close()
            line_path.close()
            stroke_style.close()

    def test_dx12_stage5_hairlines_rotated_affine_mesh_and_pattern(self):
        import subprocess
        import sys
        surface = self.surface
        dll = Path(__file__).resolve().parents[1] / "native/bin/leaflet_dx12_experiment.dll"
        if not dll.is_file() or surface.info.driver != "hardware":
            self.skipTest("DX12 hardware experiment DLL required")
        policy = os.environ.get("LEAFLET_DX12_TILES")
        if policy == "0":
            self.skipTest("DX12 tiles disabled")
        expected = (2,) if policy in ("1", "prefer") else (1, 2)
        tri = surface.create_path((("move", 8, 8), ("line", 56, 12), ("line", 28, 54), ("close",)))
        curve = surface.create_path((("move", 6, 32), ("cubic", 20, 6, 44, 58, 58, 32)))
        hairline = surface.create_stroke_style((0x80000000, 0, 0, 0, 4.0, 0.0, ()))
        try:
            def run_draws(draws, transform):
                reference = None
                backends = 0
                actual = None
                warm_deadline = time.monotonic() + 3.0
                while True:
                    with closing(surface.create_scene(64, 64, draws)) as retained:
                        if reference is None:
                            surface.begin_frame(0xffffffff)
                            surface.draw_scene(retained, transform)
                            reference = surface.read_pixels_bgra(64, 64)
                            surface.end_frame()
                        surface.take_drawn_tile_backends()
                        self.assertTrue(surface.request_sharp_scene(retained, transform))
                        deadline = time.monotonic() + 15
                        status = surface.sharp_status()
                        while status in (1, 3) and time.monotonic() < deadline:
                            time.sleep(.005)
                            status = surface.sharp_status()
                        self.assertEqual(status, 2)
                        surface.begin_frame(0xffffffff)
                        self.assertTrue(surface.draw_sharp_scene(retained, transform))
                        backends = surface.take_drawn_tile_backends()
                        actual = surface.read_pixels_bgra(64, 64)
                        surface.end_frame()
                    if policy in ("1", "prefer") and backends == 1 and time.monotonic() < warm_deadline:
                        time.sleep(.15)
                        continue
                    break
                self.assertIn(backends, expected)
                self.assertLess(self._mean_bgra_diff(actual, reference), 2.0)

            for name, xform in (
                    ("rot90", (0.0, 1.0, -1.0, 0.0, 64.0, 0.0)),
                    ("rot30", (0.8660254, 0.5, -0.5, 0.8660254, 16.0, 4.0))):
                with self.subTest(case=name):
                    run_draws([
                        ("path", tri, 0xff3070d0, 0xff102040, 2.0, None, None),
                        ("path", curve, None, 0xffe04020, 3.0, None, None),
                    ] * 36, xform)
            with self.subTest(case="hairline"):
                run_draws([
                    ("path", curve, None, 0xff204080, 1.0, None, hairline),
                    ("path", tri, 0x4080c040, 0xff106020, 1.0, None, hairline),
                ] * 36, (1.0, 0.0, 0.0, 1.0, 0.0, 0.0))

            script = (
                "import ctypes, pymupdf, time\n"
                "from contextlib import closing\n"
                "from pdfeditor.d2d_backend import D2DSurface\n"
                "from pdfeditor.rust_scene_compiler import compile_vector_page\n"
                "from tests.gpu_support_fixtures import cases\n"
                "u = ctypes.WinDLL('user32')\n"
                "u.CreateWindowExW.restype = ctypes.c_void_p\n"
                "u.CreateWindowExW.argtypes = [ctypes.c_uint32, ctypes.c_wchar_p, ctypes.c_wchar_p,"
                " ctypes.c_uint32, *([ctypes.c_int] * 4), *([ctypes.c_void_p] * 4)]\n"
                "h = u.CreateWindowExW(0, 'STATIC', 'dx12-s5', 0, 0, 0, 64, 64, None, None, None, None)\n"
                "s = D2DSurface(h, 64, 64)\n"
                "try:\n"
                "    c = cases()\n"
                "    for name in ('Mesh transformed', 'Pattern'):\n"
                "        with pymupdf.open(stream=c[name], filetype='pdf') as doc:\n"
                "            pg = doc[0]\n"
                "            comp = compile_vector_page(pg)\n"
                "            assert comp.supported, comp.reason\n"
                "            xf = (0.25, 0.0, 0.0, 0.25, 0.0, 0.0)\n"
                "            ref = None; bk = 0; act = None; dl = time.monotonic() + 3.0\n"
                "            while True:\n"
                "                with closing(s.create_rust_scene(comp, pg.rect.width, pg.rect.height)) as ret:\n"
                "                    if ref is None:\n"
                "                        s.begin_frame(0xffffffff); s.draw_scene(ret, xf)\n"
                "                        ref = s.read_pixels_bgra(64, 64); s.end_frame()\n"
                "                    s.take_drawn_tile_backends(); assert s.request_sharp_scene(ret, xf)\n"
                "                    end = time.monotonic() + 15\n"
                "                    while s.sharp_status() in (1, 3) and time.monotonic() < end: time.sleep(0.005)\n"
                "                    assert s.sharp_status() == 2\n"
                "                    s.begin_frame(0xffffffff); assert s.draw_sharp_scene(ret, xf)\n"
                "                    bk = s.take_drawn_tile_backends(); act = s.read_pixels_bgra(64, 64); s.end_frame()\n"
                "                if bk == 1 and time.monotonic() < dl: time.sleep(0.15); continue\n"
                "                break\n"
                "            diff = sum(abs(a - b) for a, b in zip(act, ref)) / max(1, len(act))\n"
                "            assert bk == 2, f'{name}: bk={bk}'\n"
                "            assert diff < 2.5, f'{name}: diff={diff}'\n"
                "finally:\n"
                "    s.close(); u.DestroyWindow(h)\n"
            )
            env = {**os.environ, "QT_QPA_PLATFORM": "offscreen", "LEAFLET_DX12_TILES": "prefer"}
            proc = subprocess.run(
                [sys.executable, "-c", script],
                capture_output=True, text=True, env=env, timeout=30)
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        finally:
            hairline.close()
            curve.close()
            tri.close()

    def test_dx12_stage5b_luminosity_lut_dashed_hairline_and_coverage_recovery(self):
        import subprocess
        import sys
        surface = self.surface
        dll = Path(__file__).resolve().parents[1] / "native/bin/leaflet_dx12_experiment.dll"
        if not dll.is_file() or surface.info.driver != "hardware":
            self.skipTest("DX12 hardware experiment DLL required")
        if os.environ.get("LEAFLET_DX12_TILES") == "0":
            self.skipTest("DX12 tiles disabled")
        script = (
            "import ctypes, pymupdf, time\n"
            "from contextlib import closing\n"
            "from pdfeditor.d2d_backend import D2DSurface\n"
            "from pdfeditor.rust_scene_compiler import compile_vector_page\n"
            "from tests.gpu_support_fixtures import cases\n"
            "u = ctypes.WinDLL('user32')\n"
            "u.CreateWindowExW.restype = ctypes.c_void_p\n"
            "u.CreateWindowExW.argtypes = [ctypes.c_uint32, ctypes.c_wchar_p, ctypes.c_wchar_p,"
            " ctypes.c_uint32, *([ctypes.c_int] * 4), *([ctypes.c_void_p] * 4)]\n"
            "h = u.CreateWindowExW(0, 'STATIC', 'dx12-s5b', 0, 0, 0, 240, 180, None, None, None, None)\n"
            "s = D2DSurface(h, 240, 180)\n"
            "try:\n"
            "    c = cases()\n"
            "    for name in ('Soft mask', 'Hairline dash', 'Backdrop blend'):\n"
            "        with pymupdf.open(stream=c[name], filetype='pdf') as doc:\n"
            "            pg = doc[0]\n"
            "            comp = compile_vector_page(pg)\n"
            "            assert comp.supported, f'{name}: {comp.reason}'\n"
            "            xf = (min(240.0 / pg.rect.width, 180.0 / pg.rect.height), 0.0, 0.0, min(240.0 / pg.rect.width, 180.0 / pg.rect.height), 0.0, 0.0)\n"
            "            ref = None; bk = 0; act = None; dl = time.monotonic() + 3.0\n"
            "            while True:\n"
            "                with closing(s.create_rust_scene(comp, pg.rect.width, pg.rect.height)) as ret:\n"
            "                    if ref is None:\n"
            "                        s.begin_frame(0xffffffff); s.draw_scene(ret, xf)\n"
            "                        ref = s.read_pixels_bgra(240, 180); s.end_frame()\n"
            "                    s.take_drawn_tile_backends(); assert s.request_sharp_scene(ret, xf)\n"
            "                    end = time.monotonic() + 15\n"
            "                    while s.sharp_status() in (1, 3) and time.monotonic() < end: time.sleep(0.005)\n"
            "                    assert s.sharp_status() == 2\n"
            "                    s.begin_frame(0xffffffff); assert s.draw_sharp_scene(ret, xf)\n"
            "                    bk = s.take_drawn_tile_backends(); act = s.read_pixels_bgra(240, 180); s.end_frame()\n"
            "                if bk == 1 and time.monotonic() < dl: time.sleep(0.15); continue\n"
            "                break\n"
            "            diff = sum(abs(a - b) for a, b in zip(act, ref)) / max(1, len(act))\n"
            "            assert bk == 2, f'{name}: bk={bk}'\n"
            "            assert diff < 2.5, f'{name}: diff={diff}'\n"
            "finally:\n"
            "    s.close(); u.DestroyWindow(h)\n"
        )
        env = {**os.environ, "QT_QPA_PLATFORM": "offscreen", "LEAFLET_DX12_TILES": "prefer"}
        proc = subprocess.run(
            [sys.executable, "-c", script],
            capture_output=True, text=True, env=env, timeout=30)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)

    def test_gpu_backend_initializes_only_selected_device(self):
        s = self.surface
        resources = s._library.spdf_gpu_backend_resources
        resources.argtypes = [ctypes.c_void_p]
        resources.restype = ctypes.c_uint32
        initial = resources(s._handle)
        if os.environ.get("LEAFLET_DX12_TILES") == "0":
            self.assertEqual(initial, 6)
        if not initial & 1:
            self.assertEqual(initial, 6)
            return
        self.assertEqual(initial, 1)
        s.begin_frame(0xffffffff)
        s.fill_rect(2, 2, 40, 40, 0xffaa3311)
        s.end_frame()
        self.assertEqual(resources(s._handle), 1)
        with closing(s.create_path([("move", 2, 2), ("line", 30, 4),
                                    ("line", 30, 40), ("close",)])) as path:
            s.begin_frame(0xffffffff)
            s.fill_path(path, 0xff446688)
            self.assertEqual(s.take_drawn_tile_backends(), 2)
            s.end_frame()
            self.assertEqual(resources(s._handle), 1)

    def test_synthetic_dx12_color_import_and_sharp_zoom(self):
        from pdfeditor.rust_scene_compiler import compile_vector_page
        s = self.surface
        flags = s._library.spdf_gpu_backend_resources
        flags.argtypes = [ctypes.c_void_p]
        flags.restype = ctypes.c_uint32
        if not (flags(s._handle) & 1) or s.info.feature_level < 0xC000 or os.environ.get("LEAFLET_DX12_TILES") == "0":
            self.skipTest("Requires native DX12 hardware backend")
        with unittest.mock.patch.dict(os.environ), pymupdf.open(
            stream=blended_mask_pdf_bytes(image=True), filetype="pdf"
        ) as doc:
            os.environ["LEAFLET_DX12_COLOR_IMPORT"] = "1"
            page = doc[0]
            compiled = compile_vector_page(page)
            self.assertTrue(compiled.supported, compiled.reason)
            s.resize(640, 480, 96.)
            with closing(s.create_rust_scene(compiled, page.rect.width, page.rect.height)) as scene:
                s.begin_frame(0xffffffff)
                try:
                    s.draw_scene(scene, (1.0, 0., 0., 1.0, 0., 0.), reuse_groups=True)
                    self.assertEqual(s.take_drawn_tile_backends(), 2)
                finally:
                    s.end_frame()
                self.assertEqual(flags(s._handle), 1, "Unexpected Direct2D factory or device")
                xf_zoom = (2.0, 0., 0., 2.0, 0., 0.)
                self.assertTrue(s.request_sharp_scene(scene, xf_zoom))
                deadline = time.monotonic() + 10
                status = s.sharp_status()
                while status in (1, 3) and time.monotonic() < deadline:
                    time.sleep(0.005)
                    status = s.sharp_status()
                self.assertEqual(status, 2)
                s.begin_frame(0xffffffff)
                try:
                    self.assertTrue(s.draw_sharp_scene(scene, xf_zoom))
                    self.assertEqual(s.take_drawn_tile_backends(), 2)
                finally:
                    s.end_frame()
                self.assertEqual(flags(s._handle), 1, "Unexpected Direct2D factory or device")

    def test_acb_dx12_color_import_keeps_d2d_device_uninitialized(self):
        import importlib.util
        from pdfeditor.rust_scene_compiler import compile_vector_page
        s = self.surface
        flags = s._library.spdf_gpu_backend_resources
        flags.argtypes = [ctypes.c_void_p]
        flags.restype = ctypes.c_uint32
        pdf = next((Path(__file__).resolve().parents[1] / "test").rglob("*ACB2015*.pdf"), None)
        if not pdf or not flags(s._handle) & 1:
            self.skipTest("Requires ACB2015 and native DX12")
        if importlib.util.find_spec("PyQt5") is None:
            self.skipTest("Requires PyQt5 for reader_widget probe")
        from pdfeditor.reader_widget import probe_d2d_backend
        with unittest.mock.patch.dict(os.environ), pymupdf.open(pdf) as doc:
            os.environ.pop("LEAFLET_DX12_COLOR_IMPORT", None)
            self.assertTrue(probe_d2d_backend().is_dx12)
            self.assertEqual(os.environ.get("LEAFLET_DX12_COLOR_IMPORT"), "1")
            page = doc[0]
            compiled = compile_vector_page(page)
            self.assertTrue(compiled.supported, compiled.reason)
            with closing(s.create_rust_scene(compiled, page.rect.width, page.rect.height)) as scene:
                s.begin_frame(0xffffffff)
                try:
                    s.draw_scene(scene, (.25, 0., 0., .25, -100., -320.))
                    self.assertEqual(s.take_drawn_tile_backends(), 2)
                finally:
                    s.end_frame()
                self.assertEqual(flags(s._handle), 1, "Unexpected Direct2D factory or device")

    def test_dx12_reader_pan_never_references_d2d(self):
        import subprocess
        import sys
        root = Path(__file__).resolve().parents[1]
        pdf = next((root / "test").rglob("*ACB2015*.pdf"), None)
        flags = self.surface._library.spdf_gpu_backend_resources
        flags.argtypes = [ctypes.c_void_p]
        if not pdf or flags(self.surface._handle) != 1:
            self.skipTest("Requires ACB2015 and native DX12")
        env = dict(os.environ, QT_QPA_PLATFORM="windows", LEAFLET_RENDER_BACKEND="gpu",
                   LEAFLET_DX12_TILES="1", LEAFLET_SCENE_PREFETCH="0")
        proc = subprocess.run(
            [sys.executable, "-X", "faulthandler", "-m", "tests.dx12_reader_pan", str(pdf)],
            cwd=root, env=env, capture_output=True, timeout=120)
        self.assertEqual(proc.returncode, 0, (proc.stdout + proc.stderr).decode(errors="replace"))

    def test_dx12_acb_photo_zoom_after_previous_path(self):
        from pdfeditor.rust_scene_compiler import compile_vector_page
        pdf = next((Path(__file__).resolve().parents[1] / 'test').rglob('*ACB2015*.pdf'), None)
        s = self.surface
        if not pdf or s.info.feature_level < 0xC000 or os.environ.get('LEAFLET_DX12_TILES') == '0':
            self.skipTest('Requires local ACB2015 and native DX12')
        s.resize(800, 600, 96.)
        with pymupdf.open(pdf) as doc:
            pg = doc[0]
            comp = compile_vector_page(pg)
            self.assertTrue(comp.supported, comp.reason)
            with closing(s.create_rust_scene(comp, pg.rect.width, pg.rect.height)) as scene, closing(
                    s.create_path([('move', 0, 0), ('line', 8, 0), ('line', 0, 8), ('close',)])) as path:
                for z in (.5, 1., 1.25, 2., 3., 4., 8., 16., 32.):
                    for x in (110, 1450):
                        xf = (z, 0., 0., z, min(0., max(800 - pg.rect.width*z, 400 - x*z)),
                              min(0., max(600 - pg.rect.height*z, 300 - 2250*z)))
                        with self.subTest(zoom=z, x=x):
                            s.begin_frame(0xffffffff)
                            try:
                                s.fill_path(path, 0xff888888)
                                s.take_drawn_tile_backends()
                                s.draw_scene(scene, xf, reuse_groups=True)
                                direct = s.take_drawn_tile_backends()
                            finally:
                                s.end_frame()
                            self.assertEqual(direct, 2)
                            self.assertTrue(s.request_sharp_scene(scene, xf))
                            deadline = time.monotonic() + 15
                            status = s.sharp_status()
                            while status in (1, 3) and time.monotonic() < deadline:
                                time.sleep(0.005)
                                status = s.sharp_status()
                            self.assertEqual(status, 2)
                            s.begin_frame(0xffffffff)
                            try:
                                self.assertTrue(s.draw_sharp_scene(scene, xf))
                                self.assertEqual(s.take_drawn_tile_backends(), 2)
                            finally:
                                s.end_frame()

    def test_dx12_wide_pan_strip_stays_on_gpu(self):
        from pdfeditor.rust_scene_compiler import compile_vector_page
        s = self.surface
        flags = s._library.spdf_gpu_backend_resources
        flags.argtypes = [ctypes.c_void_p]
        if flags(s._handle) != 1:
            self.skipTest("Requires native DX12")
        blocked = s._library.spdf_gpu_blocked_d2d_accesses
        before = blocked()
        s.resize(1280, 800, 96.)
        with pymupdf.open() as doc:
            page = doc.new_page(width=1600, height=1800)
            # Exceed the 64-fill threshold for asynchronous sharpening.
            for i in range(96):
                x = 10 + i * 12
                page.draw_rect((x, 20, x + 8, 1500), color=None, fill=(i / 96., .4, .8))
            page.draw_line((20, 20), (1230, 1500), width=4)
            compiled = compile_vector_page(page)
            self.assertTrue(compiled.supported, compiled.reason)
            with closing(s.create_rust_scene(compiled, 1600, 1800)) as scene:
                # A vertical pan exposes a 1280 x 48 strip, wider than one DX12 slot.
                for y in (0., -48., -96., -48.):
                    xf = (1., 0., 0., 1., 0., y)
                    self.assertTrue(s.request_sharp_scene(scene, xf), y)
                    deadline = time.monotonic() + 15
                    while s.sharp_status() in (1, 3) and time.monotonic() < deadline:
                        time.sleep(.005)
                    self.assertEqual(s.sharp_status(), 2)
                    s.begin_frame(0xffffffff)
                    try:
                        self.assertTrue(s.draw_sharp_scene(scene, xf))
                        self.assertEqual(s.take_drawn_tile_backends(), 2)
                    finally:
                        s.end_frame()
                    self.assertEqual(flags(s._handle), 1)
                    self.assertEqual(blocked(), before)

    def test_dx12_stage6_native_compositor_without_d3d11on12(self):
        import subprocess
        import sys
        surface = self.surface
        renderer_dll = Path(__file__).resolve().parents[1] / "native/bin/spdf_d2d_renderer.dll"
        dll = Path(__file__).resolve().parents[1] / "native/bin/leaflet_dx12_experiment.dll"
        if not renderer_dll.is_file() or not dll.is_file() or surface.info.driver != "hardware":
            self.skipTest("DX12 hardware renderer DLLs required")
        if os.environ.get("LEAFLET_DX12_TILES") == "0":
            self.skipTest("DX12 tiles disabled")
        self.assertNotIn(b"D3D11On12CreateDevice", renderer_dll.read_bytes())
        script = (
            "import ctypes, pymupdf, time\n"
            "from contextlib import closing\n"
            "from pdfeditor.d2d_backend import D2DSurface\n"
            "from pdfeditor.rust_scene_compiler import compile_vector_page\n"
            "from tests.gpu_support_fixtures import cases\n"
            "u = ctypes.WinDLL('user32')\n"
            "u.CreateWindowExW.restype = ctypes.c_void_p\n"
            "u.CreateWindowExW.argtypes = [ctypes.c_uint32, ctypes.c_wchar_p, ctypes.c_wchar_p,"
            " ctypes.c_uint32, *([ctypes.c_int] * 4), *([ctypes.c_void_p] * 4)]\n"
            "h = u.CreateWindowExW(0, 'STATIC', 'dx12-s6', 0, 0, 0, 240, 180, None, None, None, None)\n"
            "s = D2DSurface(h, 240, 180)\n"
            "try:\n"
            "    c = cases()\n"
            "    with pymupdf.open(stream=c['Backdrop blend'], filetype='pdf') as doc:\n"
            "        pg = doc[0]\n"
            "        comp = compile_vector_page(pg)\n"
            "        assert comp.supported, comp.reason\n"
            "        xf = (min(240.0 / pg.rect.width, 180.0 / pg.rect.height), 0.0, 0.0,"
            "              min(240.0 / pg.rect.width, 180.0 / pg.rect.height), 0.0, 0.0)\n"
            "        mask = s.create_bitmap_bgra(bytes([255, 255, 255, 255]) * (64 * 64), 64, 64)\n"
            "        try:\n"
            "            with closing(s.create_rust_scene(comp, pg.rect.width, pg.rect.height)) as ret:\n"
            "                s.take_drawn_tile_backends()\n"
            "                s.begin_frame(0xffe8e8e8)\n"
            "                s.draw_scene(ret, xf)\n"
            "                bk_scene = s.take_drawn_tile_backends()\n"
            "                day = s.read_pixels_bgra(240, 180)\n"
            "                s.apply_document_night([(mask, xf, pg.rect.width, pg.rect.height)])\n"
            "                night = s.read_pixels_bgra(240, 180)\n"
            "                s.end_frame()\n"
            "                assert bk_scene == 2, f'bk_scene={bk_scene}'\n"
            "                assert day != night, 'night LUT did not transform pixels'\n"
            "                s.resize(320, 240, 144.0)\n"
            "                xf2 = (xf[0] * 1.2, 0.0, 0.0, xf[3] * 1.2, 0.0, 0.0)\n"
            "                assert s.request_sharp_scene(ret, xf2)\n"
            "                end = time.monotonic() + 15\n"
            "                while s.sharp_status() in (1, 3) and time.monotonic() < end: time.sleep(0.005)\n"
            "                assert s.sharp_status() == 2\n"
            "                s.take_drawn_tile_backends()\n"
            "                s.begin_frame(0xffe8e8e8)\n"
            "                assert s.draw_sharp_scene(ret, xf2)\n"
            "                bk_sharp = s.take_drawn_tile_backends()\n"
            "                px = s.read_pixels_bgra(320, 240)\n"
            "                s.end_frame()\n"
            "                assert bk_sharp == 2, f'bk_sharp={bk_sharp}'\n"
            "                assert len(px) == 320 * 240 * 4\n"
            "        finally:\n"
            "            mask.close()\n"
            "finally:\n"
            "    s.close(); u.DestroyWindow(h)\n"
        )
        env = {**os.environ, "QT_QPA_PLATFORM": "offscreen", "LEAFLET_DX12_TILES": "1"}
        proc = subprocess.run(
            [sys.executable, "-c", script],
            capture_output=True, text=True, env=env, timeout=30)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
