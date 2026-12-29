"""Reader compositor, coordinate mapping and bounded CPU tile regressions."""

import importlib.util
import os
from pathlib import Path
import pickle
import tempfile
import unittest
from unittest.mock import Mock, patch


HAS_QT = importlib.util.find_spec("PyQt5") is not None


@unittest.skipUnless(HAS_QT, "PyQt5 is required")
class ReaderViewTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
        from PyQt5.QtWidgets import QApplication
        cls.app = QApplication.instance() or QApplication([])
        cls.app.setQuitOnLastWindowClosed(False)

    def setUp(self):
        import pymupdf as fitz
        from pdfeditor.core import Document
        from pdfeditor.reader_view import ReaderPageView
        self.directory = tempfile.TemporaryDirectory()
        path = Path(self.directory.name) / "reader.pdf"
        with fitz.open() as pdf:
            for index in range(12):
                page = pdf.new_page(width=600, height=840)
                page.draw_rect((50, 50, 260, 320), color=(1, 0, 0),
                               fill=(0.2, 0.6, 0.8))
                page.insert_text((70, 100), "Reader page %s" % index)
                if index == 1:
                    page.set_cropbox(fitz.Rect(20, 30, 580, 820))
                    page.set_rotation(90)
            pdf.save(path)
        self.doc = Document(str(path), read_only=True)
        self.view = ReaderPageView(use_opengl=False)
        self._submit_worker = self.view._raster_worker.submit
        self.view._raster_worker.submit = self._finish_test_raster
        self.view.resize(720, 560)
        self.view.show()
        self.app.processEvents()
        self.view.render_document(self.doc, [0], 0)
        self.view._render_next_tile()
        self.view.stop_rendering()

    def tearDown(self):
        self.view.clear()
        self.view.close()
        self.view.deleteLater()
        self.doc.close()
        self.app.processEvents()
        self.directory.cleanup()

    def _finish_test_raster(self, document, token, page, zoom, clip):
        try:
            if clip is None:
                pixels = (0, 0, *document.render(page, zoom))
            else:
                pixels = document.render_region(page, zoom, clip, copy_pixels=False)
        except (RuntimeError, ValueError) as error:
            self.view._accept_raster_result(token, None, str(error))
        else:
            self.view._accept_raster_result(token, pixels, None)
        return True

    def test_live_renderer_switch_preserves_pdf_zoom_rotation_position_and_selection(self):
        from PyQt5.QtCore import QRectF
        from pdfeditor import reader_view
        from pdfeditor.gpu_raster import VectorPage
        self.view.preview_zoom(3.)
        self.view._zoom_animation_timer.stop()
        self.view._apply_preview_zoom(3.)
        self.view.rotate_page_view(0, 90)
        self.view.centerOn(900, 700)
        self.view.canvas.set_selection([QRectF(60, 70, 80, 20)])
        center = self.view.mapToScene(self.view.viewport().rect().center())
        scene = VectorPage(True)
        self.doc.install_gpu_vector_page(0, scene, persist=False)
        with patch.object(reader_view, 'opengl_allowed', return_value=True), \
                patch.object(reader_view, 'probe_d2d_backend',
                             return_value=Mock(available=True, driver='hardware')):
            self.view.set_render_backend('gpu')
        self.assertTrue(self.view._d2d_requested)
        self.assertIs(self.view._document, self.doc)
        self.assertIs(self.view._vector_pages[0], scene)
        for mode in ('cpu', 'gpu', 'cpu'):
            with patch.object(reader_view, 'opengl_allowed', return_value=False):
                self.view.set_render_backend(mode)
            self.assertIs(self.view._document, self.doc)
            self.assertEqual(self.view.zoom, 3.)
            self.assertEqual(self.view.page_rotation(0), 90)
            self.assertEqual(self.view.canvas._sel_rects, [QRectF(60, 70, 80, 20)])
            after = self.view.mapToScene(self.view.viewport().rect().center())
            self.assertLessEqual(abs(after.x()-center.x()), 1.)
            self.assertLessEqual(abs(after.y()-center.y()), 1.)
        self.assertEqual(self.view.render_diagnostic(0)['mode'], 'cpu')

    def test_live_renderer_switch_releases_gpu_resources_and_retries_scene_jobs(self):
        surface = Mock()
        self.view._d2d_surface = surface
        retained, resource = Mock(), Mock()
        self.view._d2d_vector_paths[0] = (None, (), (resource,), retained)
        self.view._vector_refine_attempted.add(('failed',))
        self.view._prefetch_attempted.add(('cancelled',))
        self.view.set_render_backend('cpu')
        retained.close.assert_called_once()
        resource.close.assert_called_once()
        surface.close.assert_called_once()
        self.assertIsNone(self.view._d2d_surface)
        self.assertFalse(self.view._d2d_requested)
        self.assertFalse(self.view._vector_refine_attempted)
        self.assertFalse(self.view._prefetch_attempted)

    def test_live_renderer_switch_with_unavailable_hardware_keeps_cpu_view(self):
        from pdfeditor import reader_view
        with patch.object(reader_view, 'opengl_allowed', return_value=True), \
                patch.object(reader_view, 'probe_d2d_backend',
                             return_value=Mock(available=True, driver='warp')):
            self.view.set_render_backend('gpu')
        self.assertFalse(self.view._d2d_requested)
        self.assertEqual(self.view.render_diagnostic(0)['mode'], 'cpu')

    def finish_worker_result(self):
        import time
        deadline = time.monotonic() + 5
        while self.view._vector_refine_process is not None and time.monotonic() < deadline:
            self.view._poll_vector_refine_worker()
            time.sleep(.001)
        self.assertIsNone(self.view._vector_refine_process, 'background result did not finish')

    def test_native_rotated_viewport_preserves_fractional_coordinates(self):
        import math
        from PyQt5.QtCore import QPointF, QRectF
        from PyQt5.QtGui import QTransform
        from pdfeditor._path_packer import ReaderLayout

        zoom = 27.182134159160995
        width, height = 448.0703125, 985.296875
        native = ReaderLayout([(0, width, height, 180)], zoom)
        matrix = QTransform().translate(width * zoom, height * zoom).rotate(180).scale(zoom, zoom)
        inverse, valid = matrix.inverted()
        self.assertTrue(valid)
        point = QPointF(4866.060172005628, 24788.574379545444)
        local = inverse.map(point)
        self.assertEqual(native.page_point((point.x(), point.y())), (0, (local.x(), local.y())))

        exposed = (4200., 13300., 3515., 314.)
        visible = inverse.mapRect(QRectF(*exposed))
        pixels = visible.width() * visible.height() * 64.0 ** 2
        margin = min(1., (math.sqrt(12_000_000 / pixels) - 1) / 2) * .4
        dx, dy = visible.width() * margin, visible.height() * margin
        region = visible.adjusted(-dx, -dy, dx, dy).intersected(QRectF(0., 0., width, height))
        self.assertEqual(native.vector_region(0, exposed, 64., False, True),
                         (region.left(), region.top(), region.right(), region.bottom()))

    def test_pan_guard_prepares_before_detail_becomes_blurry(self):
        from pdfeditor.gpu_raster import VectorPage
        self.view._apply_preview_zoom(8.0)
        self.view.stop_rendering()
        self.view.horizontalScrollBar().setValue(1600)
        self.view.verticalScrollBar().setValue(1600)
        base = VectorPage(True, features=("image-downsample",))
        self.view._vector_pages[0] = base
        self.view._render_mode = "gpu"
        visible = self.view._gpu_visible_region(0)
        region = self.view._gpu_visible_region(0, padded=True)
        self.assertAlmostEqual(region[2]-region[0], 3*(visible[2]-visible[0]))
        detail = VectorPage(True, raster_scale=8, viewport=region)
        self.view._vector_viewport_pages[0] = detail
        self.view._schedule_vector_refine()
        self.assertEqual(self.view._vector_refine_pages, [])
        self.view.horizontalScrollBar().setValue(
            self.view.horizontalScrollBar().value() + round(self.view.viewport().width()*.75))
        self.assertIs(self.view._display_vector_scene(0), detail)
        self.assertFalse(self.view._viewport_scene_covers(0, detail, guard=True))
        self.view._schedule_vector_refine()
        self.assertEqual(self.view._vector_refine_pages, [0])
        self.view._vector_refine_timer.start(15)
        self.view._schedule_vector_refine(120)
        self.assertLessEqual(self.view._vector_refine_timer.remainingTime(), 15)

    def test_toolbar_zoom_starts_image_refinement_when_view_zoom_is_already_set(self):
        from pdfeditor.gpu_raster import VectorPage
        self.view._render_mode = "gpu"
        self.view._vector_pages[0] = VectorPage(True, features=("image-downsample",))
        self.view.zoom = self.view.canvas.zoom * 2
        self.view.preview_zoom(self.view.zoom)
        self.assertEqual(self.view._vector_refine_pages, [0])
        self.assertEqual(self.view._vector_refine_timer.remainingTime(), 0)

    def test_high_zoom_worker_receives_region_without_whole_page_cache_key(self):
        from pdfeditor.gpu_raster import VectorPage
        self.view._apply_preview_zoom(8.0)
        self.view.stop_rendering()
        self.view._vector_refine_scale = 8
        self.view._vector_pages[0] = VectorPage(True, features=("image-downsample",))
        process = Mock(returncode=1)
        process.poll.return_value = 1
        with patch("pdfeditor.native_scene_service.start_scene_job", return_value=process) as launch, \
                patch("pdfeditor.reader_view.subprocess.Popen", new=launch):
            self.view._start_vector_refine_worker(0)
        args = launch.call_args.args[0]
        self.assertIn("--viewport", args)
        self.assertNotIn("--disk-cache-key", args)
        self.assertNotIn("--base-scene", args)
        region = self.view._vector_refine_job["viewport"]
        index = args.index("--viewport")
        self.assertEqual(tuple(float(v) for v in args[index+1:index+5]), region)
        self.view._stop_vector_refine_worker()

    def test_native_scene_worker_receives_installed_limit(self):
        view = self.view
        process = Mock()
        command = ['scene-worker.exe', '--bridge', 'adapter.dll']
        try:
            with patch('pdfeditor.paths.gpu_scene_worker_command', return_value=command), \
                    patch('pdfeditor.settings.render_worker_limit', return_value=6), \
                    patch('pdfeditor.native_scene_service.start_scene_job', return_value=process) as launch, \
                    patch('pdfeditor.reader_view.subprocess.Popen', new=launch), \
                    patch.dict('os.environ', {'LEAFLET_PREPARE_WORKERS': 'invalid'}):
                view._start_vector_refine_worker(0)
                self.assertEqual(launch.call_args.kwargs['env']['LEAFLET_PREPARE_WORKERS'], '6')
        finally:
            view._stop_vector_refine_worker()

    def test_high_zoom_viewport_scene_pan_falls_back_and_requeues(self):
        from pdfeditor.gpu_raster import VectorPage
        self.view._apply_preview_zoom(8.0)
        self.view.stop_rendering()
        base = VectorPage(True, features=("image-downsample",))
        self.view._vector_pages[0] = base
        self.view._render_mode = "gpu"
        region = self.view._gpu_visible_region(0, padded=True)
        detail = VectorPage(True, raster_scale=8, viewport=region)
        self.view._vector_viewport_pages[0] = detail
        self.assertIs(self.view._display_vector_scene(0), detail)
        self.view._schedule_vector_refine()
        self.assertEqual(self.view._vector_refine_pages, [])
        self.view.horizontalScrollBar().setValue(
            self.view.horizontalScrollBar().value() + 800)
        self.assertIs(self.view._display_vector_scene(0), base)
        self.view._schedule_vector_refine()
        self.assertEqual(self.view._vector_refine_pages, [0])
        self.assertNotEqual(self.view._gpu_visible_region(0, padded=True), region)
        self.view.clear()
        self.assertFalse(self.view._vector_viewport_pages)

    def test_high_zoom_return_restores_packed_crop_without_starting_worker(self):
        from pdfeditor.gpu_raster import VectorPage
        from pdfeditor.render_memory import MIB, RenderMemory

        self.view._apply_preview_zoom(8.0)
        self.view.stop_rendering()
        self.view._render_mode = "gpu"
        self.view._vector_pages[0] = VectorPage(True, features=("image-downsample",))
        region = self.view._gpu_visible_region(0, padded=True)
        scale = self.view._vector_raster_scale()
        detail = VectorPage(True, raster_scale=scale, viewport=region,
                            compiled_packet=b"LFSC\x04\0\0\0" + b"x" * 131072)
        with patch('pdfeditor.core.render_memory', return_value=RenderMemory(128*MIB, 2)):
            self.doc.stash_gpu_viewport_scene(0, detail)
        self.doc._gpu_packed_cache.poll(wait=True)
        with patch.object(self.view, "_start_vector_refine_worker") as launch:
            self.view._schedule_vector_refine()
            self.view._refresh_next_vector_page()
            launch.assert_not_called()
        self.assertEqual(self.view._display_vector_scene(0), detail)

    def test_completed_viewport_scene_is_view_owned_and_can_be_revisited(self):
        from pdfeditor.gpu_raster import VectorPage
        self.view._apply_preview_zoom(8.0)
        self.view.stop_rendering()
        base = VectorPage(True, features=("image-downsample",))
        self.view._vector_pages[0] = base
        region = self.view._gpu_visible_region(0, padded=True)
        detail = VectorPage(True, raster_scale=8, viewport=region)
        directory = tempfile.mkdtemp()
        result = Path(directory) / "result.pickle"
        result.write_bytes(pickle.dumps(detail))
        generation = self.doc.render_generation
        key = (generation, 0, 8, region)
        self.view._vector_refine_attempted.add(key)
        process = Mock(returncode=0)
        process.poll.return_value = 0
        self.view._vector_refine_process = process
        self.view._vector_refine_job = dict(
            document=self.doc, generation=generation, page=0, scale=8,
            viewport=region, directory=directory, result=str(result))
        with patch.object(self.doc, "install_gpu_vector_page") as install, \
                patch.object(self.view, "_schedule_page_prefetch"):
            self.finish_worker_result()
            install.assert_not_called()
        self.assertNotIn(key, self.view._vector_refine_attempted)
        self.assertIs(self.view._vector_pages[0], base)
        self.assertEqual(self.view._display_vector_scene(0), detail)

    def test_completed_crop_covering_screen_does_not_immediately_requeue_for_margin(self):
        from pdfeditor.gpu_raster import VectorPage

        self.view._apply_preview_zoom(4.0)
        self.view.stop_rendering()
        self.view.horizontalScrollBar().setValue(800)
        self.view.verticalScrollBar().setValue(800)
        self.view._render_mode = "gpu"
        self.view._vector_pages[0] = VectorPage(True, features=("image-downsample",))
        scale = self.view._vector_raster_scale()
        region = self.view._gpu_visible_region(0)
        detail = VectorPage(True, raster_scale=scale, viewport=region)
        directory = tempfile.mkdtemp()
        result = Path(directory) / "result.pickle"
        result.write_bytes(pickle.dumps(detail))
        process = Mock(returncode=0)
        process.poll.return_value = 0
        self.view._vector_refine_process = process
        self.view._vector_refine_job = dict(
            document=self.doc, generation=self.doc.render_generation, page=0,
            scale=scale, viewport=region, directory=directory, result=str(result))
        self.finish_worker_result()

        self.assertEqual(self.view._display_vector_scene(0), detail)
        self.assertFalse(self.view._viewport_scene_covers(0, detail, guard=True))
        self.assertFalse(self.view._vector_refine_pages)
        self.assertFalse(self.view._vector_refine_timer.isActive())
        self.view.horizontalScrollBar().setValue(self.view.horizontalScrollBar().value() + 8)
        self.assertEqual(self.view._vector_refine_pages, [0])

    def test_density_refresh_keeps_page_zoom_and_scene(self):
        from pdfeditor.dpi_refresh import refresh_widget_layout
        self.view.zoom = 1.25
        self.view.render_document(self.doc, [1], 1)
        self.view._render_next_tile()
        preview = self.view._previews[1]
        self.view.horizontalScrollBar().setValue(30)
        self.view.verticalScrollBar().setValue(70)
        scroll = (self.view.horizontalScrollBar().value(), self.view.verticalScrollBar().value())
        with patch.object(self.view, "_release_d2d_surface") as release:
            refresh_widget_layout(self.view)
            self.view.refresh_display_density()
        release.assert_called_once_with()
        self.assertEqual(self.view.zoom, 1.25)
        self.assertEqual(self.view.canvas._active_page, 1)
        self.assertIs(self.view._previews[1], preview)
        self.assertEqual((self.view.horizontalScrollBar().value(), self.view.verticalScrollBar().value()), scroll)

    def finish_tiles(self):
        self.view._plan_tiles()
        self.view._tile_timer.stop()
        while self.view._pending:
            self.view._render_next_tile()
            self.view._tile_timer.stop()

    def test_idle_prefetch_prioritizes_next_page_and_obeys_memory(self):
        from pdfeditor.render_memory import RenderMemory, MIB
        self.view._d2d_requested = True
        with patch("pdfeditor.render_memory.render_memory",
                   return_value=RenderMemory(512 * MIB, 4)), \
                patch.object(self.view, "_start_vector_refine_worker") as worker:
            self.assertEqual(self.view._nearby_prefetch_pages(), [1, 2, 3, 4])
            self.view._prefetch_next_page()
            worker.assert_called_once_with(1, speculative=True, scale=1.0)
            worker.reset_mock()
            self.view._vector_refine_pages = [0]
            self.view._prefetch_next_page()
            worker.assert_not_called()
            self.view._vector_refine_pages.clear()
            self.doc._gpu_vector_cache_bytes = self.doc.gpu_scene_memory_budget()
            self.view._prefetch_next_page()
            worker.assert_not_called()
        self.doc._gpu_vector_cache_bytes = 0
        self.view._d2d_requested = False

    def test_prefetched_scene_is_available_when_turning_page(self):
        from pdfeditor.gpu_raster import VectorPage, VectorPath
        scene = VectorPage(True, items=(VectorPath((("move", 0, 0),)),))
        self.view._d2d_requested = True
        self.doc.install_gpu_vector_page(1, scene, persist=False, speculative=True)
        with patch.object(self.doc, "gpu_vector_page", side_effect=AssertionError("extraction")):
            self.assertIs(self.view._gpu_vector_page(self.doc, 1), scene)
        self.view._d2d_requested = False

    def _start_fake_prefetch_pool(self, count=4, budget=1024):
        from pdfeditor.render_memory import RenderMemory, MIB
        self.view._d2d_requested = True
        self.view._vector_refine_scale = 1.
        self.enterContext(patch('pdfeditor.render_memory.render_memory',
            return_value=RenderMemory(budget * MIB, 16)))
        self.enterContext(patch('pdfeditor.render_memory.process_memory_bytes', return_value=0))
        self.enterContext(patch('pdfeditor.settings.render_worker_limit', return_value=4))
        self.spawn = Mock(side_effect=lambda *a, **kw: Mock(poll=Mock(return_value=None)))
        self.enterContext(patch('pdfeditor.native_scene_service.start_scene_job',new=self.spawn))
        self.enterContext(patch('pdfeditor.reader_view.subprocess.Popen',new=self.spawn))
        for page in range(1, count + 1):
            self.view._start_vector_refine_worker(page, speculative=True)

    def test_parallel_prefetch_caps_four_and_releases_all_jobs_on_close(self):
        self._start_fake_prefetch_pool(6)
        self.assertEqual(list(self.view._prefetch_jobs), [1, 2, 3, 4])
        jobs = list(self.view._prefetch_jobs.values())
        self.view.clear()
        self.assertFalse(self.view._prefetch_jobs)
        for job in jobs:
            job['process'].terminate.assert_called_once()
            self.assertFalse(Path(job['directory']).exists())

    def test_parallel_prefetch_reserves_memory_and_sheds_later_jobs_on_growth(self):
        from pdfeditor.render_memory import MIB
        self._start_fake_prefetch_pool(4, budget=256)
        self.assertEqual(list(self.view._prefetch_jobs), [1, 2])
        second = self.view._prefetch_jobs[2]['process']
        with patch('pdfeditor.render_memory.process_memory_bytes', return_value=160 * MIB):
            self.view._trim_prefetch_workers()
        self.assertEqual(list(self.view._prefetch_jobs), [1])
        second.terminate.assert_called_once()
        self.assertEqual(self.view.prefetch_diagnostic()['worker_reserved_bytes'], 192 * MIB)

    def test_page_turn_promotes_one_parallel_worker_without_restarting_it(self):
        self._start_fake_prefetch_pool()
        selected = self.view._prefetch_jobs[2]
        others = [j for p, j in self.view._prefetch_jobs.items() if p != 2]
        self.view.render_document(self.doc, [2], 2)
        self.assertIs(self.view._vector_refine_process, selected['process'])
        self.assertFalse(selected['speculative'])
        self.assertEqual(set(self.view._prefetch_jobs), {1, 3, 4})
        self.assertEqual(self.spawn.call_count, 4)
        selected['process'].terminate.assert_not_called()
        for job in others:
            job['process'].terminate.assert_not_called()

    def test_foreground_preparation_keeps_nearby_workers(self):
        self._start_fake_prefetch_pool()
        jobs = list(self.view._prefetch_jobs.values())
        self.view._start_vector_refine_worker(0)
        self.assertEqual(len(self.view._prefetch_jobs), 4)
        self.assertIsNotNone(self.view._vector_refine_process)
        for job in jobs:
            job['process'].terminate.assert_not_called()

    def test_document_revision_cancels_every_parallel_worker(self):
        self._start_fake_prefetch_pool()
        jobs = list(self.view._prefetch_jobs.values())
        self.doc.invalidate_render(0)
        self.view._poll_vector_refine_worker()
        self.assertFalse(self.view._prefetch_jobs)
        self.assertEqual(self.view.prefetch_diagnostic()['worker_reserved_bytes'], 0)
        for job in jobs:
            job['process'].terminate.assert_called_once()

    def test_parallel_results_complete_out_of_order_without_overwriting_visible_page(self):
        from pdfeditor.gpu_raster import VectorPage
        self._start_fake_prefetch_pool()
        visible = dict(self.view._vector_pages)
        jobs = dict(self.view._prefetch_jobs)
        results = {}
        for page in (3, 1, 4, 2):
            scene = VectorPage(True, raster_scale=1.)
            results[page] = scene
            job = jobs[page]
            job['process'].poll.return_value = 0
            job['result_reader'] = Mock(done=Mock(return_value=True),
                                        take=Mock(return_value=(scene, None)))
            self.view._poll_vector_refine_worker()
            self.assertNotIn(page, self.view._prefetch_jobs)
            self.assertIs(self.doc.cached_gpu_vector_page(page, 1, memory_only=True), scene)
        self.assertEqual(self.view._vector_pages, visible)
        self.assertFalse(self.view._vector_refine_poll_timer.isActive())
        for job in jobs.values():
            # The mocked result reader replaces the real file cleanup owner.
            import shutil
            shutil.rmtree(job['directory'], ignore_errors=True)

    def test_prefetch_order_follows_page_turn_direction(self):
        from pdfeditor.render_memory import RenderMemory, MIB
        with patch("pdfeditor.render_memory.render_memory",
                   return_value=RenderMemory(512 * MIB, 4)):
            self.view.render_document(self.doc, [5], 5)
            self.assertEqual(self.view._nearby_prefetch_pages(), [6, 4, 7, 3])
            self.view.render_document(self.doc, [4], 4)
            self.assertEqual(self.view._nearby_prefetch_pages(), [3, 5, 2, 6])

    def test_prefetched_geometry_survives_zoom_until_images_refine(self):
        from pdfeditor.gpu_raster import VectorPage
        scene = VectorPage(True, features=("image-downsample",), raster_scale=1)
        self.doc.install_gpu_vector_page(1, scene, persist=False, speculative=True)
        self.view._prefetch_ready[1] = (self.doc.render_generation, id(scene))
        self.view._d2d_requested = True
        self.view.zoom = 1.5
        with patch.object(self.doc, "gpu_vector_page", side_effect=AssertionError("reparse")):
            self.view.render_document(self.doc, [1], 1)
            self.assertIs(self.view._vector_pages[1], scene)
            self.assertEqual(self.view.zoom, 1.5)
            self.assertIn(1, self.view._vector_refine_pages)
            self.assertEqual(self.view.prefetch_diagnostic()["prefetch_hit"], 1)
            self.doc.invalidate_render(1)
            self.assertIsNot(self.view._gpu_vector_page(self.doc, 1), scene)
        self.view._d2d_requested = False

    def test_foreground_scene_preempts_speculative_process(self):
        from pdfeditor.gpu_raster import VectorPage
        self.view._gpu_initial_frame_pending = False
        self.view._render_mode = "gpu"
        self.view._vector_pages[0] = VectorPage(False, reason="GPU scene awaiting first frame")
        self.view._vector_refine_document = self.doc
        self.view._vector_refine_scale = self.view._vector_raster_scale()
        self.view._vector_refine_pages = [0]
        self.view._vector_refine_process = Mock()
        self.view._vector_refine_job = {"speculative": True}
        with patch.object(self.view, "_stop_vector_refine_worker") as stop, \
                patch.object(self.view, "_start_vector_refine_worker") as start:
            self.view._refresh_next_vector_page()
            stop.assert_called_once()
            start.assert_called_once_with(0)
        self.view._vector_refine_process = self.view._vector_refine_job = None

    def test_running_prefetch_stops_when_memory_pressure_rises(self):
        from pdfeditor.render_memory import RenderMemory, MIB
        self.view._vector_refine_process = Mock(poll=Mock(return_value=None))
        self.view._vector_refine_job = dict(speculative=True, document=self.doc,
                                           generation=self.doc.render_generation)
        with patch("pdfeditor.render_memory.render_memory",
                   return_value=RenderMemory(16 * MIB, 0)), \
                patch.object(self.view, "_stop_vector_refine_worker") as stop:
            self.view._poll_vector_refine_worker()
            stop.assert_called_once()
        self.view._vector_refine_process = self.view._vector_refine_job = None

    def test_prefetch_can_be_disabled_for_ab_measurement(self):
        self.view._d2d_requested = True
        with patch.dict(os.environ, {"LEAFLET_SCENE_PREFETCH": "0"}), \
                patch.object(self.view, "_start_vector_refine_worker") as worker:
            self.view._schedule_page_prefetch()
            self.assertFalse(self.view._prefetch_timer.isActive())
            self.view._prefetch_next_page()
            worker.assert_not_called()
        self.view._d2d_requested = False

    def test_first_frame_metrics_are_recorded_once_per_switch(self):
        self.view._page_switch_started = 10.0
        with patch("time.perf_counter", return_value=10.025):
            self.view._finish_initial_gpu_frame()
        self.assertAlmostEqual(self.view.prefetch_diagnostic()["page_switch_to_first_frame_ms"], 25)
        self.view._finish_initial_gpu_frame()
        self.assertAlmostEqual(self.view.prefetch_diagnostic()["page_switch_to_first_frame_ms"], 25)

    def _deliver_prefetch_result(self, scene, generation=None, scale=1.0):
        directory = tempfile.mkdtemp(dir=self.directory.name)
        result = Path(directory) / "scene.pickle"
        with result.open("wb") as stream:
            pickle.dump(scene, stream)
        self.view._vector_refine_process = Mock(poll=Mock(return_value=0), returncode=0)
        self.view._vector_refine_job = dict(
            speculative=True, document=self.doc, page=1, scale=scale,
            generation=self.doc.render_generation if generation is None else generation,
            directory=directory, result=str(result))
        self.finish_worker_result()

    def test_late_prefetch_keeps_zoom_independent_scene_but_rejects_old_revision(self):
        from pdfeditor.gpu_raster import VectorPage
        from pdfeditor.render_memory import RenderMemory, MIB
        with patch("pdfeditor.render_memory.render_memory",
                   return_value=RenderMemory(256 * MIB, 2)):
            self.view.zoom = 2
            self._deliver_prefetch_result(VectorPage(True), scale=1)
            self.assertTrue(self.doc.cached_gpu_vector_page(1, 2, memory_only=True).supported)
            generation = self.doc.render_generation
            self.doc.invalidate_render(1)
            self._deliver_prefetch_result(VectorPage(True), generation=generation)
            self.assertIsNone(self.doc.cached_gpu_vector_page(1, 2, memory_only=True))

    def test_structural_fallback_is_reused_only_at_same_revision_and_scale(self):
        from pdfeditor.gpu_raster import VectorPage
        from pdfeditor.render_memory import RenderMemory, MIB
        with patch("pdfeditor.render_memory.render_memory",
                   return_value=RenderMemory(256 * MIB, 2)):
            self._deliver_prefetch_result(VectorPage(False, reason="unsupported test operation"))
            self.assertEqual(self.view._gpu_vector_page(self.doc, 1).reason, "unsupported test operation")
            self.view.zoom = 2
            self.assertEqual(self.view._gpu_vector_page(self.doc, 1).reason, "GPU scene awaiting first frame")
            self.view.zoom = 1
            self.doc.invalidate_render(1)
            self.assertEqual(self.view._gpu_vector_page(self.doc, 1).reason, "GPU scene awaiting first frame")
    def test_nearby_native_scene_survives_page_turn_but_not_document_edit(self):
        from pdfeditor.gpu_raster import VectorPage, VectorPath
        from pdfeditor.render_memory import RenderMemory, MIB
        scene = VectorPage(True, items=(VectorPath((("move", 0, 0),)),))
        self.doc.install_gpu_vector_page(0, scene, persist=False)
        resource, retained = Mock(closed=False), Mock(closed=False)
        self.view._d2d_vector_paths[0] = (scene, (), {resource}, retained)
        with patch("pdfeditor.render_memory.render_memory",
                   return_value=RenderMemory(512 * MIB, 2)):
            self.view.render_document(self.doc, [1], 1)
            self.assertIn(0, self.view._d2d_vector_paths)
            retained.close.assert_not_called()
            self.doc.invalidate_render(0)
            self.view._trim_nearby_native_pages()
            self.assertNotIn(0, self.view._d2d_vector_paths)
            retained.close.assert_called_once()
            resource.close.assert_called_once()

    def test_scroll_keeps_next_page_preparation_running(self):
        job = {"speculative": True, "generation": 0, "page": 1, "scale": 1.0}
        self.view._vector_refine_job = job
        self.view._prefetch_attempted.add((0, 1, 1.0))
        with patch.object(self.view, "_stop_vector_refine_worker") as stop:
            self.view._pause_page_prefetch()
            stop.assert_not_called()
            self.assertIn((0, 1, 1.0), self.view._prefetch_attempted)
            stop.reset_mock()
            job["speculative"] = False
            self.view._pause_page_prefetch()
            stop.assert_not_called()
        self.view._vector_refine_job = None

    def test_recent_native_page_survives_distant_page_turn_without_upload(self):
        from pdfeditor.gpu_raster import VectorPage, VectorPath
        scene = VectorPage(True, items=(VectorPath((("move", 0, 0),)),))
        self.doc.install_gpu_vector_page(0, scene, persist=False)
        retained = Mock(closed=False)
        self.view._d2d_vector_paths[0] = (scene, (), (), retained)
        self.view.render_document(self.doc, [8], 8)
        self.assertIn(0, self.view._d2d_vector_paths)
        retained.close.assert_not_called()
        self.view.render_document(self.doc, [0], 0)
        self.view._d2d_surface = Mock()
        self.view._native_vector_draws(0, scene)
        self.view._d2d_surface.create_rust_scene.assert_not_called()
        self.view._d2d_surface.create_scene.assert_not_called()
        self.view._d2d_surface = None
        self.assertIs(self.view._d2d_vector_paths[0][3], retained)

    def test_entering_prefetched_page_promotes_the_running_worker(self):
        job = dict(document=self.doc, generation=self.doc.render_generation,
                   page=1, scale=1., speculative=True)
        self.view._vector_refine_job = job
        self.view._vector_refine_process = Mock()
        try:
            with patch.object(self.view, '_stop_vector_refine_worker') as stop:
                self.view.render_document(self.doc, [1], 1)
                stop.assert_not_called()
                self.assertIs(self.view._vector_refine_job, job)
                self.assertFalse(job['speculative'])
        finally:
            self.view._vector_refine_job = self.view._vector_refine_process = None

    def test_idle_prefetch_uploads_prepared_vector_page_without_rasterizing_it(self):
        from pdfeditor.gpu_raster import VectorPage
        prepared = VectorPage(True, compiled_packet=b'owned-vector-packet', command_count=30000)
        self.doc.install_gpu_vector_page(1, prepared, persist=False)
        self.view._prefetch_attempted.add((self.doc.render_generation, 1, 1.))
        surface = Mock()
        surface.create_rust_scene.return_value = Mock(closed=False)
        self.view._d2d_requested = True
        self.view._gpu_initial_frame_pending = False
        self.view._d2d_surface = surface
        try:
            with patch.object(self.doc, 'render', side_effect=AssertionError('rasterized prefetch')):
                self.view._prefetch_next_page()
            surface.create_rust_scene.assert_called_once_with(prepared, *self.doc.page_size(1))
            self.assertIs(self.view._d2d_vector_paths[1][0], prepared)
        finally:
            self.view._d2d_surface = None
            self.view._d2d_requested = False

    def test_vram_pressure_releases_inactive_gpu_resources_but_keeps_vector_data(self):
        from pdfeditor.gpu_raster import VectorPage
        class Surface:
            supports_video_memory_query = True
            def video_memory(self):
                return 1024, 2048
        scene = VectorPage(True)
        self.doc.install_gpu_vector_page(1, scene, persist=False)
        retained = Mock(closed=False)
        self.view._d2d_vector_paths[1] = (scene, (), (), retained)
        self.view._d2d_surface = Surface()
        try:
            self.view._trim_nearby_native_pages()
            retained.close.assert_called_once()
            self.assertIs(self.doc.cached_gpu_vector_page(1, memory_only=True), scene)
        finally:
            self.view._d2d_surface = None

    def test_memory_can_prepare_more_than_32_nearby_pages_and_pressure_stops_it(self):
        from pdfeditor.gpu_raster import VectorPage
        from pdfeditor.render_memory import RenderMemory, MIB
        from unittest.mock import PropertyMock
        self.doc.install_gpu_vector_page(0, VectorPage(True), persist=False)
        with patch.object(type(self.doc), 'page_count', new_callable=PropertyMock, return_value=200), \
                patch('pdfeditor.render_memory.render_memory', return_value=RenderMemory(512*MIB, 16)):
            self.assertGreater(len(self.view._nearby_prefetch_pages()), 32)
        with patch('pdfeditor.render_memory.render_memory', return_value=RenderMemory(16*MIB, 0)):
            self.assertEqual(self.view._nearby_prefetch_pages(), [])

    def test_native_gpu_retention_has_no_128_page_cap(self):
        from pdfeditor.gpu_raster import VectorPage
        from pdfeditor.render_memory import MIB
        scene = VectorPage(True)
        for page in range(1, 151):
            self.view._d2d_vector_paths[page] = (scene, (), (), Mock(closed=False))
        with patch.object(self.doc, 'cached_gpu_vector_page', return_value=scene), \
                patch('pdfeditor.render_memory.vector_gpu_budget', return_value=64*MIB):
            self.view._trim_nearby_native_pages()
        self.assertEqual(len(self.view._d2d_vector_paths), 150)
        with patch('pdfeditor.render_memory.vector_gpu_budget', return_value=0):
            self.view._trim_nearby_native_pages()
        self.assertEqual(len(self.view._d2d_vector_paths), 0)

    def test_document_edit_discards_retained_previews_and_gpu_pages(self):
        from pdfeditor.gpu_raster import VectorPage
        retained = Mock(closed=False)
        self.view._d2d_vector_paths[0] = (VectorPage(True), (), (), retained)
        preview = self.view._previews[0]
        self.doc.invalidate_render(0)
        self.view.render_document(self.doc, [0], 0)
        self.view._render_next_tile()
        retained.close.assert_called_once()
        self.assertIsNot(self.view._previews[0], preview)

    def test_hidpi_scroll_uses_the_same_physical_pixel_phase(self):
        with patch.object(self.view.viewport(), 'devicePixelRatioF', return_value=1.25):
            transform = self.view._retained_page_transform(0)
            for coordinate in transform[4:]:
                self.assertAlmostEqual(coordinate * 1.25, round(coordinate * 1.25))

    def test_background_prefetch_installs_real_worker_result_without_changing_view(self):
        import time
        from pdfeditor.render_memory import RenderMemory, MIB
        self.view._d2d_requested = True
        visible = dict(self.view._vector_pages)
        memory = RenderMemory(1024 * MIB, 4)
        with patch("pdfeditor.render_memory.render_memory", return_value=memory), \
                patch("pdfeditor.core.render_memory", return_value=memory), \
                patch("pdfeditor.settings.render_worker_limit", return_value=4):
            for _ in range(4):
                self.view._prefetch_next_page()
            self.assertEqual(len(self.view._prefetch_jobs), 4)
            self.assertIsNone(self.view._vector_refine_process)
            self.assertTrue(all(j["speculative"] for j in self.view._prefetch_jobs.values()))
            deadline = time.monotonic() + 15
            while self.view._prefetch_jobs and time.monotonic() < deadline:
                self.view._poll_vector_refine_worker()
                time.sleep(.01)
            self.assertFalse(self.view._prefetch_jobs)
            for page in range(1, 5):
                cached = self.doc.cached_gpu_vector_page(page, 1, memory_only=True)
                self.assertIsNotNone(cached, (page, self.view._prefetch_failures))
                self.assertTrue(cached.supported)
            prepared = self.doc.cached_gpu_vector_page(1, 1, memory_only=True)
            self.assertIsNotNone(prepared)
            self.assertTrue(prepared.supported)
            self.assertEqual(self.view._vector_pages, visible)
        self.view._d2d_requested = False

    def test_cpu_diagnostic_retains_native_failure(self):
        self.view._backend_failure = "native renderer ABI mismatch"
        info = self.view.render_diagnostic(0)
        self.assertEqual(info["mode"], "cpu")
        self.assertIn("ABI mismatch", info["reason"])

    def test_auto_zoom_prepares_images_in_worker_and_retains_current_scene(self):
        from pdfeditor.gpu_raster import VectorPage
        scene = VectorPage(True, features=("image-downsample",), raster_scale=1)
        self.view._vector_pages[0] = scene
        self.view._render_mode = "auto"
        self.view.zoom = 2
        self.view._vector_refine_scale = self.view._vector_raster_scale()
        self.view._vector_refine_document = self.doc
        self.view._vector_refine_pages = [0]
        with patch.object(self.view, "_start_vector_refine_worker") as worker, \
                patch.object(self.doc, "gpu_vector_page", side_effect=AssertionError):
            self.view._refresh_next_vector_page()
        worker.assert_called_once_with(0)
        self.assertIs(self.view._vector_pages[0], scene)

    def test_repeated_image_uploads_one_bitmap(self):
        from pdfeditor.gpu_raster import VectorImage, VectorPage
        pixels = bytes((0, 0, 255, 255)) * 4
        scene = VectorPage(True, items=(
            VectorImage(pixels, 2, 2, 8, (10, 0, 0, 10, 0, 0)),
            VectorImage(pixels, 2, 2, 8, (10, 0, 0, 10, 20, 0))))
        surface = Mock()
        self.view._d2d_surface = surface
        draws = self.view._native_vector_draws(0, scene)
        surface.create_bitmap_bgra.assert_called_once()
        self.assertEqual(len(draws), 2)
        self.assertIs(draws[0][1], draws[1][1])

    def test_forced_gpu_zoom_uses_worker_without_blocking_current_scene(self):
        from pdfeditor.gpu_raster import VectorPage
        scene = VectorPage(True, features=("image-downsample",), raster_scale=1)
        self.view._render_mode = "gpu"
        self.view._vector_pages[0] = scene
        self.view.zoom = 2
        self.view._vector_refine_scale = self.view._vector_raster_scale()
        self.view._vector_refine_document = self.doc
        self.view._vector_refine_pages = [0]
        with patch.object(self.view, "_start_vector_refine_worker") as worker, \
                patch.object(self.doc, "gpu_vector_page", side_effect=AssertionError):
            self.view._refresh_next_vector_page()
        worker.assert_called_once_with(0)
        self.assertIs(self.view._vector_pages[0], scene)

    def test_gradient_diagnostics_separate_gpu_drawing_from_cpu_bitmaps(self):
        from pdfeditor.legacy_app import _render_diagnostic_summary
        from pdfeditor.i18n import language, set_language
        previous = language()
        try:
            set_language("en")
            text, tip = _render_diagnostic_summary({
                "mode": "direct", "features": ("shading", "vector-shading")})
            self.assertEqual(text, "GPU rendering")
            self.assertNotIn("shading bitmap preparation", tip)
            self.assertIn("gradient colors and geometry preparation", tip)
            self.assertEqual(len(tip.splitlines()), 2)
            self.assertTrue(tip.splitlines()[0].startswith("CPU responsibilities: "))
            self.assertTrue(tip.splitlines()[1].startswith("GPU responsibilities: "))
            self.assertIn("gradient drawing", tip.splitlines()[1])
            text, tip = _render_diagnostic_summary({
                "mode": "composite", "features": ("shading", "raster-shading", "cpu-island")})
            self.assertEqual(text, "CPU+GPU rendering")
            self.assertIn("shading bitmap preparation", tip)
            self.assertIn("blend/transparency region rasterization", tip)
            for features in (("image", "image-downsample"),
                             ("image", "alpha-image-fusion", "clip-mask", "vector-shading")):
                text, tip = _render_diagnostic_summary({"mode": "composite", "features": features})
                self.assertEqual(text, "GPU rendering")
                self.assertNotIn("shading bitmap preparation", tip)
                self.assertIn("image decoding and pixel preparation", tip.splitlines()[0])
                self.assertIn("image drawing", tip.splitlines()[1])
            for feature in ('raster-pattern', 'text-raster-fallback'):
                text, _tip = _render_diagnostic_summary({"mode": "composite", "features": (feature,)})
                self.assertEqual(text, "CPU+GPU rendering")
        finally:
            set_language(previous)

    def test_gpu_image_diagnostic_labels_match_in_both_languages(self):
        from pdfeditor.legacy_app import _render_diagnostic_summary
        from pdfeditor.i18n import language, set_language
        previous = language()
        try:
            for locale, expected, cpu_label in (("en", "GPU rendering", "CPU+GPU rendering"),
                                               ("ko", "GPU 렌더링", "CPU+GPU 렌더링")):
                set_language(locale)
                for mode in ("direct", "composite"):
                    with self.subTest(locale=locale, mode=mode):
                        text, tip = _render_diagnostic_summary({"mode": mode, "features": (
                            "image", "jpeg-ycbcr", "gpu-color-management", "gpu-image-mask", "gpu-mask", "gpu-pattern")})
                        self.assertEqual(text, expected)
                        gpu_tip = tip.splitlines()[1]
                        for label in (("image drawing", "image color conversion", "transparency mask composition", "repeating pattern drawing")
                                      if locale == "en" else ("이미지 그리기", "이미지 색상 변환", "투명 마스크 합성", "반복 무늬 그리기")):
                            self.assertIn(label, gpu_tip)
                        for feature in ("cpu-island", "raster-shading", "raster-pattern", "text-raster-fallback"):
                            text, _ = _render_diagnostic_summary({"mode": mode, "features": ("image", feature)})
                            self.assertEqual(text, cpu_label)
        finally:
            set_language(previous)

    def test_opengl_diagnostic_distinguishes_rendering_and_composition(self):
        from pdfeditor.legacy_app import _render_diagnostic_summary
        text, tooltip = _render_diagnostic_summary({
            "mode": "composite", "reason": "OpenGL CPU tiles",
            "backend_failure": "native renderer is not built"})
        self.assertIn("CPU", text)
        self.assertIn("OpenGL", text)
        self.assertEqual(len(tooltip.splitlines()), 2)
        self.assertIn("CPU", tooltip.splitlines()[0])
        self.assertIn("GPU", tooltip.splitlines()[1])
        self.assertNotIn("native renderer is not built", tooltip)

    def test_zoom_immediately_reuses_images_and_preserves_pointer(self):
        from PyQt5.QtCore import QPoint
        from PyQt5.QtTest import QSignalSpy
        zooms = QSignalSpy(self.view.zoom_changed)
        self.view.preview_zoom(2)
        self.view.centerOn(600, 700)
        cursor = QPoint(260, 240)
        before = self.view.canvas._page_point(self.view.mapToScene(cursor))
        viewport_changes = QSignalSpy(self.view.viewport_changed)
        with patch.object(self.doc, "render") as full, \
                patch.object(self.doc, "render_region") as tile:
            self.view.preview_zoom(8, cursor)
            full.assert_not_called()
            tile.assert_not_called()
        after = self.view.canvas._page_point(self.view.mapToScene(cursor))
        self.assertEqual(before[0], after[0])
        self.assertLess((before[1] - after[1]).manhattanLength(), 0.3)
        self.assertEqual(self.view.canvas.zoom, 8)
        self.assertEqual(self.view.sceneRect().width(), 4800)
        self.assertLess(self.view.canvas.width(), 1000)
        self.assertLessEqual(self.view.viewport().width(), 720)
        self.assertTrue(self.view._refine_timer.isActive())
        self.assertEqual([call[0] for call in zooms], [2, 8])
        self.assertEqual(len(viewport_changes), 1)

    def test_animated_zoom_reports_actual_intermediate_scale_and_exact_target(self):
        from PyQt5.QtCore import QPoint
        from PyQt5.QtTest import QSignalSpy
        self.view.preview_zoom(2)
        self.view.centerOn(600, 700)
        cursor = QPoint(260, 240)
        before = self.view.canvas._page_point(self.view.mapToScene(cursor))
        zooms = QSignalSpy(self.view.zoom_changed)
        with patch("pdfeditor.reader_view.time.monotonic",
                   side_effect=(100.0, 100.06, 100.12)):
            self.view._start_zoom_animation(4, cursor)
            self.view._zoom_animation_timer.stop()
            self.view._animate_zoom_step()
            middle = self.view.zoom
            self.assertGreater(middle, 2)
            self.assertLess(middle, 4)
            self.assertEqual(zooms[-1][0], middle)
            mapped = self.view.canvas._page_point(self.view.mapToScene(cursor))
            self.assertLess((mapped[1] - before[1]).manhattanLength(), 0.3)
            self.view._zoom_animation_timer.stop()
            self.view._animate_zoom_step()
        self.assertEqual(self.view.zoom, 4)
        self.assertEqual(self.view.canvas.zoom, 4)
        self.assertEqual(zooms[-1][0], 4)
        after = self.view.canvas._page_point(self.view.mapToScene(cursor))
        self.assertLess((after[1] - before[1]).manhattanLength(), 0.3)

    def test_animated_zoom_timer_reaches_exact_target(self):
        from PyQt5.QtCore import QPoint
        from PyQt5.QtTest import QTest
        cursor = QPoint(260, 240)
        before = self.view.canvas._page_point(self.view.mapToScene(cursor))
        self.view._start_zoom_animation(2, cursor)
        QTest.qWait(180)
        self.assertFalse(self.view._zoom_animation_timer.isActive())
        self.assertEqual(self.view.zoom, 2)
        self.assertEqual(self.view.canvas.zoom, 2)
        after = self.view.canvas._page_point(self.view.mapToScene(cursor))
        self.assertLess((after[1] - before[1]).manhattanLength(), 0.3)

    def test_only_requested_pages_have_bounded_previews(self):
        from pdfeditor.reader_view import PREVIEW_PIXELS
        with patch.object(self.doc, "render", wraps=self.doc.render) as render:
            self.view.render_document(self.doc, [10, 11], 11)
            self.view._render_next_tile()
            self.view._render_next_tile()
        self.assertEqual([call.args[0] for call in render.call_args_list], [10, 11])
        self.assertEqual(set(self.view._previews), {10, 11})
        self.assertEqual(self.view.canvas._active_page, 11)
        for pix in self.view._previews.values():
            self.assertLessEqual(pix.width() * pix.height(), PREVIEW_PIXELS + 3000)
        self.view.render_document(self.doc, [11], 11)
        self.assertEqual(set(self.view._previews), {11})

    def test_high_zoom_uses_visible_small_tiles_not_full_page(self):
        from pdfeditor.reader_view import MAX_VISIBLE_TILES, TILE_PIXELS
        for zoom in (8, 32):
            with self.subTest(zoom=zoom):
                self.view.preview_zoom(zoom)
                self.view.centerOn(300*zoom, 420*zoom)
                with patch.object(self.doc, "render") as full, \
                        patch.object(self.doc, "render_region", wraps=self.doc.render_region) as region:
                    self.finish_tiles()
                full.assert_not_called()
                self.assertGreater(region.call_count, 0)
                self.assertLessEqual(region.call_count, MAX_VISIBLE_TILES)
                for pixmap, rect in self.view._tiles.values():
                    self.assertLessEqual(pixmap.width(), TILE_PIXELS + 3)
                    self.assertLessEqual(pixmap.height(), TILE_PIXELS + 3)
                    self.assertLess(rect.width(), 65)

    def test_3200_percent_gpu_margin_stays_bounded_at_high_dpi(self):
        from pdfeditor.gpu_raster import VectorPage
        self.view.preview_zoom(self.view.ZOOM_MAX)
        self.view.centerOn(300*self.view.zoom, 420*self.view.zoom)
        self.view.stop_rendering()
        with patch.object(self.view.viewport(), 'devicePixelRatioF', return_value=2):
            scale = self.view._vector_raster_scale()
            region = self.view._gpu_visible_region(0, padded=True)
            self.assertLessEqual((region[2]-region[0])*(region[3]-region[1])*scale*scale,
                                 12_000_001)
            self.assertLessEqual(scale, 64)
            detail = VectorPage(True, raster_scale=scale, viewport=region)
            self.view._vector_pages[0] = VectorPage(True, features=('image-downsample',))
            self.view._vector_viewport_pages[0] = detail
            bar = self.view.horizontalScrollBar()
            bar.setValue(bar.value()+round(self.view.viewport().width()*1.5))
            self.assertFalse(self.view._viewport_scene_covers(0, detail))
            self.view._schedule_vector_refine()
            self.assertEqual(self.view._vector_refine_pages, [0])

    def test_prefetch_keeps_hidden_pages_at_base_density_even_at_3200_percent(self):
        from pdfeditor.render_memory import RenderMemory, MIB
        self.view._d2d_requested = True
        self.view.zoom = self.view.ZOOM_MAX
        self.assertGreaterEqual(self.view._vector_raster_scale(), 32)
        with patch('pdfeditor.render_memory.render_memory', return_value=RenderMemory(512*MIB, 2)), \
                patch.object(self.view, '_start_vector_refine_worker') as launch:
            self.view._prefetch_next_page()
        launch.assert_called_once_with(1, speculative=True, scale=1.0)
        self.assertEqual(self.view._vector_refine_scale, 1)

    def test_tile_lru_is_bounded_across_zoom_and_page_changes(self):
        from pdfeditor import reader_view
        with patch.object(reader_view, "TILE_CACHE_BYTES", 3 * 1024 * 1024):
            for page in (0, 1, 2):
                self.view.render_document(self.doc, [page], page)
                for zoom in (2, 4, 8):
                    self.view.preview_zoom(zoom)
                    self.finish_tiles()
                    self.assertLessEqual(self.view._tile_bytes, reader_view.TILE_CACHE_BYTES)
                    self.assertEqual(self.view._tile_bytes, sum(
                        pix.width() * pix.height() * 4
                        for pix, _rect in self.view._tiles.values()))

    def test_zoom_burst_keeps_tiles_and_rejects_late_failure(self):
        self.finish_tiles()
        previous = set(self.view._tiles)
        token = ("tile", self.doc.render_generation, next(iter(previous)))
        errors = []
        self.view.render_failed.connect(errors.append)
        for step in range(1, 11):
            self.view.preview_zoom(1 + step / 10)
        self.assertEqual(self.view.zoom, 2)
        self.assertTrue(previous.issubset(self.view._tiles))
        self.view._accept_raster_result(token, None, "obsolete")
        self.assertFalse(errors)
        self.finish_tiles()
        self.assertTrue(self.view._wanted)
        rect = self.view._visible_scene_rect()
        expected = self.view._reader_layout.tiles(
            rect.getRect(), [0], 2.0, self.view.viewport().devicePixelRatioF())
        self.assertEqual(self.view._wanted, set(expected))

    def test_same_view_reuses_cached_tiles(self):
        self.finish_tiles()
        keys = set(self.view._tiles)
        with patch.object(self.doc, "render_region") as region:
            self.finish_tiles()
        region.assert_not_called()
        self.assertEqual(keys, self.view._wanted)

    def test_thumbnail_center_and_visible_marker_agree(self):
        from PyQt5.QtCore import QPointF
        self.view.preview_zoom(8)
        self.view.center_on_page_fraction(QPointF(0.6, 0.7))
        marker = self.view.visible_page_rect()
        self.assertAlmostEqual(marker.center().x(), 0.6, delta=0.001)
        self.assertAlmostEqual(marker.center().y(), 0.7, delta=0.001)
        self.view.preview_zoom(0.3)
        self.assertIsNone(self.view.visible_page_rect())

    def test_two_page_ctrl_click_activates_correct_pdf_coordinates(self):
        from PyQt5.QtCore import QPointF, Qt
        from PyQt5.QtTest import QTest
        self.view.zoom = 0.4
        self.view.render_document(self.doc, [0, 1], 0)
        rect = self.view.canvas._pages[1][2]
        self.assertEqual(rect.left(), 600 * 0.4 + 16)
        position = self.view.mapFromScene(rect.topLeft() + QPointF(100, 100) * 0.4)
        activated, clicked = [], []
        self.view.canvas.page_activated.connect(activated.append)
        self.view.canvas.ctrl_clicked.connect(clicked.append)
        QTest.mouseClick(self.view.viewport(), Qt.LeftButton, Qt.ControlModifier, position)
        self.assertEqual(activated, [1])
        self.assertEqual(len(clicked), 1)
        self.assertLess((clicked[0] - QPointF(100, 100)).manhattanLength(), 1)

    def test_selection_and_hand_drag_are_forwarded(self):
        from PyQt5.QtCore import QEvent, QPointF, Qt
        from PyQt5.QtGui import QMouseEvent
        self.view.preview_zoom(2)
        self.view.centerOn(600, 700)
        start = self.view.viewport().rect().center()
        end = start + QPointF(30, 20).toPoint()
        selected = []
        self.view.canvas.drag_selected.connect(lambda a, b: selected.append((a, b)))
        def drag():
            for name, event_type, point, button, buttons in (
                ("mousePressEvent", QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton),
                ("mouseMoveEvent", QEvent.MouseMove, end, Qt.NoButton, Qt.LeftButton),
                ("mouseReleaseEvent", QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton),
            ):
                event = QMouseEvent(event_type, QPointF(point),
                                    QPointF(self.view.viewport().mapToGlobal(point)),
                                    button, buttons, Qt.NoModifier)
                getattr(self.view, name)(event)
        drag()
        self.assertEqual(len(selected), 1)
        self.assertEqual(selected[0][1] - selected[0][0], QPointF(15, 10))
        self.view.set_interaction_mode("hand")
        before = self.view.verticalScrollBar().value()
        drag()
        self.assertEqual(self.view.verticalScrollBar().value(), before - 20)
        self.assertEqual(len(selected), 1)
        self.assertEqual(self.view.viewport().cursor().shape(), Qt.OpenHandCursor)

    def test_search_rect_can_scroll_into_view(self):
        from PyQt5.QtCore import QRectF
        self.view.preview_zoom(8)
        rect = QRectF(350, 640, 20, 15)
        self.view.ensure_rect_visible(rect)
        self.assertTrue(self.view._visible_scene_rect().contains(QRectF(2800, 5120, 160, 120)))

    def test_middle_drag_moves_both_axes_and_preserves_tool_and_selection(self):
        from PyQt5.QtCore import QEvent, QPoint, QPointF, QRectF, Qt
        from PyQt5.QtGui import QMouseEvent
        from PyQt5.QtTest import QSignalSpy
        self.view.preview_zoom(2)
        selected = [QRectF(50, 60, 80, 20)]
        self.view.canvas.set_selection(selected)
        cleared = QSignalSpy(self.view.canvas.selection_cleared)
        clicked = QSignalSpy(self.view.canvas.clicked)
        linked = QSignalSpy(self.view.canvas.ctrl_clicked)
        for mode, cursor, press in (("select", Qt.IBeamCursor, QEvent.MouseButtonPress),
                                    ("hand", Qt.OpenHandCursor, QEvent.MouseButtonPress),
                                    ("select", Qt.IBeamCursor, QEvent.MouseButtonDblClick)):
            with self.subTest(mode=mode):
                self.view.set_interaction_mode(mode)
                self.view.centerOn(600, 700)
                h, v = self.view.horizontalScrollBar(), self.view.verticalScrollBar()
                before = h.value(), v.value()
                start = self.view.viewport().rect().center()
                for kind, pos, button, buttons in (
                        (press, start, Qt.MiddleButton, Qt.MiddleButton),
                        (QEvent.MouseMove, start + QPoint(30, 20), Qt.NoButton, Qt.MiddleButton),
                        (QEvent.MouseButtonRelease, start + QPoint(30, 20), Qt.MiddleButton, Qt.NoButton)):
                    event = QMouseEvent(kind, QPointF(pos),
                                        QPointF(self.view.viewport().mapToGlobal(pos)),
                                        button, buttons, Qt.ControlModifier)
                    self.app.sendEvent(self.view.viewport(), event)
                    if kind == press:
                        self.assertEqual(self.view.viewport().cursor().shape(), Qt.ClosedHandCursor)
                self.assertEqual((h.value(), v.value()), (before[0]-30, before[1]-20))
                self.assertEqual(self.view.canvas.interaction_mode, mode)
                self.assertEqual(self.view.viewport().cursor().shape(), cursor)
                self.assertEqual(self.view.canvas._sel_rects, selected)
        self.assertEqual((len(cleared), len(clicked), len(linked)), (0, 0, 0))

    def test_middle_drag_bypasses_editor_object_controller(self):
        from PyQt5.QtCore import QEvent, QPoint, QPointF, Qt
        from PyQt5.QtGui import QMouseEvent
        self.view.preview_zoom(2)
        self.view.centerOn(600, 700)
        controller = Mock(drag=None)
        controller.mouse.return_value = True  # An active editor tool consumes input.
        self.view.object_controller = controller
        before = self.view.horizontalScrollBar().value(), self.view.verticalScrollBar().value()
        start = self.view.viewport().rect().center()
        try:
            for name, kind, pos, button, buttons in (
                    ("mousePressEvent", QEvent.MouseButtonPress, start, Qt.MiddleButton, Qt.MiddleButton),
                    ("mouseMoveEvent", QEvent.MouseMove, start + QPoint(25, 15), Qt.NoButton, Qt.MiddleButton),
                    ("mouseReleaseEvent", QEvent.MouseButtonRelease, start + QPoint(25, 15), Qt.MiddleButton, Qt.NoButton)):
                event = QMouseEvent(kind, QPointF(pos),
                                    QPointF(self.view.viewport().mapToGlobal(pos)),
                                    button, buttons, Qt.NoModifier)
                getattr(self.view, name)(event)
            controller.mouse.assert_not_called()
            self.assertEqual((self.view.horizontalScrollBar().value(),
                              self.view.verticalScrollBar().value()),
                             (before[0]-25, before[1]-15))
        finally:
            del self.view.object_controller

    def test_middle_pan_ends_on_focus_loss_and_only_its_button_releases_it(self):
        from PyQt5.QtCore import QEvent, QPointF, Qt
        from PyQt5.QtGui import QFocusEvent, QMouseEvent
        start = self.view.viewport().rect().center()
        def send(kind, button, buttons):
            event = QMouseEvent(kind, QPointF(start),
                                QPointF(self.view.viewport().mapToGlobal(start)),
                                button, buttons, Qt.NoModifier)
            self.app.sendEvent(self.view.viewport(), event)
        send(QEvent.MouseButtonPress, Qt.MiddleButton, Qt.MiddleButton)
        send(QEvent.MouseButtonRelease, Qt.LeftButton, Qt.MiddleButton)
        self.assertTrue(self.view.canvas.is_panning)
        self.view.focusOutEvent(QFocusEvent(QEvent.FocusOut))
        self.assertFalse(self.view.canvas.is_panning)
        self.assertEqual(self.view.viewport().cursor().shape(), Qt.IBeamCursor)
        send(QEvent.MouseButtonPress, Qt.MiddleButton, Qt.MiddleButton)
        send(QEvent.MouseMove, Qt.NoButton, Qt.NoButton)  # A release was lost outside the window.
        self.assertFalse(self.view.canvas.is_panning)

    def test_hide_clear_and_document_change_cancel_pending_tiles(self):
        self.view._plan_tiles()
        self.assertTrue(self.view._pending)
        self.view.hide()
        self.assertFalse(self.view._pending)
        self.assertFalse(self.view._tile_timer.isActive())
        self.assertFalse(self.view._refine_timer.isActive())
        self.view.show()
        self.finish_tiles()
        self.assertTrue(self.view._tiles)
        from pdfeditor.core import Document
        other = Document(self.doc.path, read_only=True)
        try:
            self.view.render_document(other, [0], 0)
            self.assertFalse(self.view._tiles)
            self.view.clear()
            self.assertIsNone(self.view._document)
            self.assertFalse(self.view._pending)
            self.assertFalse(self.view._previews)
        finally:
            other.close()

    def test_invalid_gl_context_falls_back_without_losing_document(self):
        self.view.preview_zoom(4)
        self.finish_tiles()
        self.view.centerOn(1200, 1600)
        state = (self.view.horizontalScrollBar().value(), self.view.verticalScrollBar().value())
        tiles = set(self.view._tiles)
        self.view._gpu_surface = Mock(isValid=Mock(return_value=False))
        self.view._verify_gpu()
        self.assertEqual(self.view.composition_backend, "cpu")
        self.assertIs(self.view._document, self.doc)
        self.assertEqual(tiles, set(self.view._tiles))
        self.assertEqual(state, (self.view.horizontalScrollBar().value(), self.view.verticalScrollBar().value()))

    def test_render_device_distinguishes_hardware_direct2d_from_warp(self):
        from types import SimpleNamespace

        self.view._d2d_surface = Mock(
            info=SimpleNamespace(driver="hardware"))
        self.assertEqual(self.view.render_device, "gpu")
        self.assertEqual(self.view.composition_backend, "direct2d")
        self.view._d2d_surface.info.is_dx12 = True
        self.assertEqual(self.view.composition_backend, "dx12")
        self.view._d2d_surface.info.is_dx12 = False
        self.view._d2d_surface.info.driver = "warp"
        self.assertEqual(self.view.render_device, "cpu")
        self.view._d2d_surface = None

    def test_page_diagnostic_distinguishes_direct_composite_and_fallback(self):
        from pdfeditor.gpu_raster import VectorPage, VectorPath

        commands = (("move", 0, 0), ("line", 10, 10))
        self.view._d2d_requested = True
        self.view._vector_pages = {
            0: VectorPage(True, (VectorPath(
                commands, stroke_argb=0xff000000),), features=("vector",)),
            1: VectorPage(True, features=("image", "vector")),
            2: VectorPage(False, reason="unsupported operation: begin-mask",
                          features=("vector",)),
        }
        self.assertEqual(self.view.render_diagnostic(0)["mode"], "direct")
        self.assertEqual(self.view.render_diagnostic(1)["mode"], "direct")
        for features in (("image", "image-downsample"), ("stencil", "clip-mask"),
                         ("image", "gpu-color-management", "gpu-image-mask", "gpu-mask"),
                         ("image", "jpeg-ycbcr"), ("gpu-pattern",)):
            self.view._vector_pages[1] = VectorPage(True, features=features)
            self.assertEqual(self.view.render_diagnostic(1)["mode"], "direct")
        for feature in ("raster-shading", "cpu-island", "text-raster-fallback", "raster-pattern"):
            self.view._vector_pages[1] = VectorPage(True, features=("image", feature))
            self.assertEqual(self.view.render_diagnostic(1)["mode"], "composite")
        fallback = self.view.render_diagnostic(2)
        self.assertEqual(fallback["mode"], "fallback")
        self.assertEqual(fallback["reason"], "unsupported operation: begin-mask")
        self.view._vector_pages[3] = VectorPage(
            False, reason="GPU scene deferred by complexity probe",
            features=("deferred-scene",))
        self.assertEqual(self.view.render_diagnostic(3)["mode"], "pending")
        self.view._d2d_requested = False

    def test_diagnostic_lists_backends_from_the_displayed_frame(self):
        from pdfeditor.legacy_app import _render_diagnostic_summary
        from pdfeditor.gpu_raster import VectorPage

        self.view._d2d_requested = True
        self.view._vector_pages[0] = VectorPage(True, features=("vector",))
        for backends in (("D2D",), ("DX12",), ("D2D", "DX12")):
            self.view._tile_backends[0] = backends
            info = self.view.render_diagnostic(0)
            self.assertEqual(info["backends"], backends)
            self.assertTrue(_render_diagnostic_summary(info)[0].endswith(" + ".join(backends)))

    def test_pending_diagnostic_reports_gpu_preparation(self):
        from pdfeditor.legacy_app import _render_diagnostic_summary

        text, tooltip = _render_diagnostic_summary({
            "mode": "pending",
            "reason": "GPU scene deferred by complexity probe",
            "features": ("deferred-scene",),
        })
        self.assertEqual(text, "GPU preparing")
        self.assertIn("CPU", tooltip)
        self.assertIn("GPU", tooltip)

    def test_localization_preserves_the_current_renderer_diagnostic(self):
        from types import SimpleNamespace
        from PyQt5.QtWidgets import QLabel
        from pdfeditor import i18n
        from pdfeditor.legacy_app import DocumentTab, _render_diagnostic_summary

        label = QLabel()
        tab = SimpleNamespace(
            doc=self.doc, view=self.view, page_index=0, _render_diagnostic_label=label,
            is_editor_overview=lambda: False)
        with patch("pdfeditor.legacy_app.settings.render_diagnostics", return_value=True):
            previous_language = i18n.language()
            i18n.install(self.app, "en")
            try:
                for language in ("en", "ko"):
                    i18n.set_language(language)
                    for info in (
                        {"mode": "pending", "reason": "GPU scene awaiting first frame"},
                        {"mode": "direct", "features": ("gpu-mask",)},
                        {"mode": "fallback", "reason": "GPU scene worker timed out"},
                    ):
                        with patch.object(self.view, "render_diagnostic", return_value=info):
                            DocumentTab._update_render_diagnostic(tab)
                        self.assertEqual((label.text(), label.toolTip()), _render_diagnostic_summary(info))
            finally:
                i18n.set_language(previous_language)
                label.deleteLater()

    def test_raster_label_tracks_completed_frames_not_composition_device(self):
        from types import SimpleNamespace
        self.view._gpu_surface = Mock()
        self.view._gpu_surface.isValid.return_value = True
        self.assertEqual(self.view.rasterization_device(0), "CPU")
        self.view._gpu_surface = None
        self.view._d2d_surface = Mock(info=SimpleNamespace(driver="hardware"))
        try:
            self.assertEqual(self.view.rasterization_device(0), "CPU")
            self.view._rasterized_pages = {0: "GPU", 1: "CPU", 2: "CPU+GPU"}
            self.assertEqual(self.view.rasterization_device(0), "GPU")
            self.assertEqual(self.view.rasterization_device(1), "CPU")
            self.assertEqual(self.view.rasterization_device(2), "CPU+GPU")
            self.view._d2d_surface.info.driver = "warp"
            self.assertEqual(self.view.rasterization_device(0), "CPU")
        finally:
            self.view._d2d_surface = None

    def test_hidden_tab_retains_its_gpu_label_after_releasing_surface(self):
        view = self.view
        surface = Mock()
        surface.info.driver = "hardware"
        view._d2d_surface = surface
        view._rasterized_pages = {0: "GPU"}
        view.hide()

        self.assertIsNone(view._d2d_surface)
        surface.close.assert_called_once()
        self.assertEqual(view.rasterization_device(0), "GPU")
        view.set_render_backend("cpu")
        self.assertEqual(view.rasterization_device(0), "CPU")

    def test_forced_gpu_mode_rejects_direct2d_warp(self):
        from types import SimpleNamespace
        from pdfeditor import reader_view

        with patch.object(reader_view, "opengl_allowed", return_value=True), \
                patch.object(reader_view.settings, "render_backend",
                             return_value="gpu"), \
                patch.object(
                    reader_view, "probe_d2d_backend",
                    return_value=SimpleNamespace(available=True, driver="warp")):
            view = reader_view.ReaderPageView()
        try:
            self.assertFalse(view._d2d_requested)
            self.assertEqual(view.composition_backend, "cpu")
        finally:
            view.close()

    def test_direct2d_uploads_tiles_and_draws_interaction_overlays(self):
        from PyQt5.QtCore import QRectF

        class Bitmap:
            closed = False

            def close(self):
                self.closed = True

        class Surface:
            def __init__(self):
                self.created = []
                self.drawn = []
                self.filled = []
                self.stroked = []

            def create_bitmap_bgra(self, pixels, width, height, stride):
                self.created.append((len(pixels), width, height, stride))
                return Bitmap()

            def begin_frame(self, _color):
                pass

            def set_transform(self, *values):
                self.transform = values

            def draw_bitmap(self, bitmap, *rect):
                self.drawn.append((bitmap, rect))

            def fill_rect(self, *values):
                self.filled.append(values)

            def stroke_rect(self, *values):
                self.stroked.append(values)

            def end_frame(self):
                pass

        self.finish_tiles()
        self.view.canvas.set_selection([QRectF(60, 70, 80, 20)])
        self.view.canvas.set_search([QRectF(50, 50, 20, 15)], QRectF(80, 50, 20, 15))
        self.view.canvas.set_edit_boxes([QRectF(70, 110, 90, 24)])
        surface = Surface()
        from types import SimpleNamespace
        surface.info = SimpleNamespace(driver="hardware")
        self.view._d2d_surface = surface
        ratio = max(1.0, self.view.viewport().devicePixelRatioF())
        self.view._d2d_size = (self.view.viewport().size(), ratio)
        self.view._paint_gpu()
        self.assertGreaterEqual(len(surface.created), 2)
        self.assertGreaterEqual(len(surface.drawn), 2)
        self.assertEqual(len(surface.filled), 3)
        self.assertEqual(len(surface.stroked), 1)
        created = len(surface.created)
        self.view._paint_gpu()
        self.assertEqual(len(surface.created), created)
        old_preview = self.view._d2d_previews[0][1]
        self.view.render_document(self.doc, [1], 1)
        self.assertTrue(old_preview.closed)
        self.assertNotIn(0, self.view._d2d_previews)
        self.view._d2d_surface = None
        self.view._d2d_previews.clear()
        self.view._d2d_tiles.clear()

    def test_supported_vector_page_skips_cpu_tiles_and_rasterizes_paths(self):
        from pdfeditor.gpu_raster import VectorPage, VectorPath

        scene = VectorPage(True, (VectorPath(
            (("move", 20, 20), ("line", 120, 20),
             ("line", 120, 100), ("close",)),
            fill_argb=0xff0080ff, stroke_argb=0xffff0000,
            stroke_width=2),))
        native_path = Mock(closed=False)
        surface = Mock()
        surface.create_path.return_value = native_path
        surface.info.driver = "hardware"
        self.view._d2d_surface = surface
        ratio = max(1.0, self.view.viewport().devicePixelRatioF())
        self.view._d2d_size = (self.view.viewport().size(), ratio)
        self.view._d2d_requested = True
        self.view._vector_pages[0] = scene

        self.view._paint_gpu()
        self.assertEqual(self.view.rasterization_device(0), "GPU")
        surface.create_path.assert_called_once_with(
            scene.paths[0].commands, even_odd=False)
        surface.fill_path.assert_called_once_with(native_path, 0xff0080ff)
        surface.stroke_path.assert_called_once_with(native_path, 0xffff0000, 2)
        surface.create_bitmap_bgra.assert_not_called()
        self.view._plan_tiles()
        self.assertFalse(self.view._pending)

        self.view._d2d_surface = None
        self.view._d2d_vector_paths.clear()
        self.view._d2d_requested = False

    def test_retained_vector_scene_is_created_once_and_replayed_per_frame(self):
        from pdfeditor.gpu_raster import VectorPage, VectorPath

        class RetainedSurface(Mock):
            supports_retained_scenes = True

        scene = VectorPage(True, (VectorPath(
            (("move", 20, 20), ("line", 120, 20),
             ("line", 120, 100), ("close",)),
            fill_argb=0xff0080ff),))
        native_path = Mock(closed=False)
        retained = Mock(closed=False)
        surface = RetainedSurface()
        surface.create_path.return_value = native_path
        surface.create_scene.return_value = retained
        surface.draw_sharp_scene.return_value = False
        self.view._d2d_surface = surface

        self.view._draw_vector_page(0, scene)
        self.view._draw_vector_page(0, scene)

        surface.create_scene.assert_called_once()
        self.assertEqual(surface.draw_scene.call_count, 2)
        self.assertTrue(surface.draw_scene.call_args.kwargs["reuse_groups"])
        surface.draw_scene_preview.return_value = True
        self.view._zoom_animation_timer.start(1000)
        self.view._draw_vector_page(0, scene)
        surface.draw_scene_preview.assert_called_once()
        self.assertEqual(surface.draw_scene.call_count, 2)
        # Missing raster falls back to normal rendering; settled zoom always
        # draws live vectors at the final scale with optional group snapshots.
        surface.draw_scene_preview.return_value = False
        self.view._draw_vector_page(0, scene)
        self.assertEqual(surface.draw_scene.call_count, 3)
        self.view._zoom_animation_timer.stop()
        self.view._draw_vector_page(0, scene)
        self.assertEqual(surface.draw_scene.call_count, 4)
        self.assertEqual(surface.draw_scene_preview.call_count, 2)
        self.view._zoom_animation_timer.start(1000)
        self.view._d2d_vector_paths[0] = (scene, range(256), (), retained)
        with patch.object(self.view, "_native_vector_draws") as upload:
            self.view._draw_vector_page(0, scene)
            upload.assert_not_called()
        surface.draw_bitmap.assert_called_once()
        self.assertEqual(surface.draw_scene.call_count, 4)
        self.view._zoom_animation_timer.stop()
        surface.fill_path.assert_not_called()
        self.view._d2d_surface = None
        self.view._d2d_vector_paths.clear()

    def test_sharp_refinement_waits_for_idle_and_displays_partial_tiles(self):
        retained = Mock(closed=False)
        surface = Mock()
        surface.request_sharp_scene.return_value = True
        surface.sharp_status.return_value = 1
        self.view._d2d_surface = surface
        self.view._d2d_vector_paths[0] = (None, (), (), retained)
        self.view._zoom_animation_timer.start(1000)
        self.view._start_sharp_refine()
        surface.request_sharp_scene.assert_not_called()
        self.view._zoom_animation_timer.stop()
        self.view._start_sharp_refine()
        surface.request_sharp_scene.assert_called_once()
        self.assertTrue(self.view._sharp_events.isActive())
        with patch.object(self.view.viewport(), "update") as update:
            self.view._on_sharp_event()
            update.assert_not_called()
            surface.sharp_status.return_value = 3
            self.view._on_sharp_event()
            update.assert_called_once()
            self.assertTrue(self.view._sharp_events.isActive())
            update.reset_mock()
            surface.sharp_status.return_value = 2
            self.view._on_sharp_event()
            update.assert_called_once()
        self.assertFalse(self.view._sharp_events.isActive())
        surface.request_sharp_scene.return_value = False
        self.view._start_sharp_refine()
        self.assertEqual(surface.request_sharp_scene.call_count, 2)
        self.view._start_sharp_refine()
        self.assertEqual(surface.request_sharp_scene.call_count, 2)
        self.view.stop_rendering()
        surface.cancel_sharp.assert_called()
        self.assertFalse(self.view._sharp_refine_timer.isActive())
        self.view._d2d_surface = None
        self.view._d2d_vector_paths.clear()

    def test_scrollbar_space_stays_reserved_when_zoom_changes_overflow(self):
        view = self.view
        view.preview_zoom(0.5)
        self.app.processEvents()
        size = view.viewport().size()
        bars = (view.horizontalScrollBar(), view.verticalScrollBar())
        self.assertTrue(all(bar.isVisible() and bar.maximum() == 0 for bar in bars))

        view.preview_zoom(2.0)
        self.app.processEvents()
        self.assertTrue(all(bar.isVisible() and bar.maximum() > 0 for bar in bars))
        self.assertEqual(view.viewport().size(), size)

        view.preview_zoom(0.5)
        self.app.processEvents()
        self.assertTrue(all(bar.isVisible() and bar.maximum() == 0 for bar in bars))
        self.assertEqual(view.viewport().size(), size)

    def test_motion_lod_waits_for_zoom_and_pan_to_settle(self):
        from pdfeditor.gpu_raster import VectorPage

        view = self.view
        view._adaptive_lod = True
        view.preview_zoom(2.0)
        self.app.processEvents()
        surface = Mock()
        surface.request_sharp_scene.return_value = True
        view._d2d_surface = surface
        view._d2d_size = (view.viewport().size(), max(1.0, view.viewport().devicePixelRatioF()))
        view._d2d_vector_paths[0] = (VectorPage(True, features=("gpu-mask",)), range(300), (), Mock(closed=False))
        try:
            view._start_zoom_animation(2.2)
            self.assertFalse(view._lod_fast_motion)
            view._start_zoom_animation(3.0)
            self.assertTrue(view._lod_fast_motion)
            self.assertFalse(view._zoom_sharp_after_frame)
            view._start_sharp_refine()
            surface.request_sharp_scene.assert_not_called()
            view._zoom_animation_timer.stop()
            view._apply_preview_zoom(3.0, view._zoom_animation_position,
                                     view._zoom_animation_anchor, keep_sharp_refine=True)
            self.assertTrue(view._sharp_refine_timer.isActive())
            view._gpu_pan_idle_timer.start(1000)
            view._start_sharp_refine()
            surface.request_sharp_scene.assert_not_called()
            view._gpu_pan_idle_timer.stop()
            view._update_viewport_widget()
            view._start_sharp_refine()
            surface.request_sharp_scene.assert_called_once()
        finally:
            view.stop_rendering()
            view._d2d_surface = None
            view._d2d_vector_paths.clear()

    def test_zoom_prepares_the_latest_target_and_keeps_the_job_at_settle(self):
        from pdfeditor.gpu_raster import VectorPage

        view = self.view
        view.preview_zoom(2.0)
        self.app.processEvents()
        surface = Mock()
        surface.request_sharp_scene.return_value = True
        view._d2d_surface = surface
        view._d2d_size = (view.viewport().size(), max(1.0, view.viewport().devicePixelRatioF()))
        retained = Mock(closed=False)
        view._d2d_vector_paths[0] = (VectorPage(True, features=("gpu-mask",)), range(300), (), retained)
        try:
            view._start_zoom_animation(2.5)
            view._zoom_sharp_after_frame = False
            view._start_sharp_refine()
            surface.request_sharp_scene.assert_called_once()
            self.assertEqual(surface.request_sharp_scene.call_args.args[1][:4], (2.5, 0, 0, 2.5))
            self.assertFalse(view._sharp_events.isActive())
            view._animate_zoom_step()
            self.assertIsNotNone(view._sharp_pending_key)

            surface.cancel_sharp.reset_mock()
            view._start_zoom_animation(3.125)
            surface.cancel_sharp.assert_called_once()
            view._start_sharp_refine()
            view._start_zoom_animation(3.125)
            surface.cancel_sharp.assert_called_once()
            self.assertEqual(surface.request_sharp_scene.call_count, 2)
            self.assertEqual(surface.request_sharp_scene.call_args.args[1][:4], (3.125, 0, 0, 3.125))
            view._zoom_animation_timer.stop()
            view._apply_preview_zoom(3.125, view._zoom_animation_position,
                                     view._zoom_animation_anchor, keep_sharp_refine=True)

            expected = (retained, view._retained_page_transform(0), view._d2d_size)
            self.assertEqual(view._sharp_pending_key, (0, expected))
            self.assertTrue(view._sharp_events.isActive())
            view._start_sharp_refine()
            self.assertEqual(surface.request_sharp_scene.call_count, 2)
        finally:
            view.stop_rendering()
            view._d2d_surface = None
            view._d2d_vector_paths.clear()

    def test_sharp_refinement_does_not_render_crop_left_behind_by_a_pan(self):
        from pdfeditor.gpu_raster import VectorPage

        detail = VectorPage(True, raster_scale=4, viewport=(0, 0, 1, 1))
        self.view._d2d_surface = Mock()
        self.view._d2d_vector_paths[0] = (detail, range(300), (), Mock())
        self.view._start_sharp_refine()

        self.view._d2d_surface.request_sharp_scene.assert_not_called()
        self.assertIsNone(self.view._sharp_pending_key)

    def test_scroll_keeps_overlapping_gpu_job_but_cancels_distant_or_rescaled_work(self):
        retained = Mock(closed=False)
        surface = Mock()
        self.view._d2d_surface = surface
        self.view._d2d_vector_paths[0] = (None, (), (), retained)
        previous = (2., 0., 0., 2., 0., 0.)
        key = (retained, previous, self.view._d2d_size)
        self.view._sharp_pending_key = (0, key)
        self.view._sharp_events.start()
        with patch.object(self.view, '_retained_page_transform', return_value=(2., 0., 0., 2., 0., -50.)):
            self.view._viewport_moved()
        surface.cancel_sharp.assert_not_called()
        self.assertTrue(self.view._sharp_events.isActive())
        self.assertEqual(self.view._sharp_pending_key, (0, key))
        for transform in ((2., 0., 0., 2., 0., -5000.), (3., 0., 0., 3., 0., -50.)):
            self.view._sharp_pending_key = (0, key)
            with patch.object(self.view, '_retained_page_transform', return_value=transform):
                self.view._viewport_moved()
            self.assertIsNone(self.view._sharp_pending_key)
        self.assertEqual(surface.cancel_sharp.call_count, 2)
        self.view._d2d_surface = None
        self.view._d2d_vector_paths.clear()

    def test_sharp_viewport_schedules_background_margin_refresh(self):
        from pdfeditor.gpu_raster import VectorPage
        scene = VectorPage(True)
        retained = Mock(closed=False)
        surface = Mock()
        surface.draw_sharp_scene.return_value = True
        surface.request_sharp_scene.return_value = True
        self.view._d2d_surface = surface
        self.view._d2d_vector_paths[0] = (scene, (), (), retained)
        self.view._sharp_attempted.clear()
        with patch.object(self.view, '_native_vector_draws', return_value=()):
            self.view._draw_vector_page(0, scene)
        self.assertTrue(self.view._sharp_refine_timer.isActive())
        self.view._start_sharp_refine()
        surface.request_sharp_scene.assert_called_once()
        self.assertTrue(self.view._sharp_events.isActive())
        surface.draw_scene.assert_not_called()
        self.view._d2d_surface = None
        self.view._d2d_vector_paths.clear()

    def test_poster_waits_for_exact_gpu_tiles_without_synchronous_coarse_replay(self):
        from pdfeditor.gpu_raster import VectorPage
        scene = VectorPage(True, features=('gpu-mask',))
        retained = Mock(closed=False)
        surface = Mock()
        surface.draw_sharp_scene.return_value = False
        surface.draw_scene_preview.return_value = True
        surface.request_sharp_scene.return_value = True
        self.view._d2d_surface = surface
        self.view._d2d_vector_paths[0] = (scene, range(300), (), retained)
        with patch.object(self.view, '_native_vector_draws', return_value=range(300)):
            self.view._draw_vector_page(0, scene)
            surface.draw_scene.assert_not_called()
            self.assertTrue(self.view._sharp_refine_timer.isActive())
            self.assertEqual(self.view._sharp_refine_timer.interval(), 0)
            self.view._start_sharp_refine()
            self.view._draw_vector_page(0, scene)
            surface.request_sharp_scene.assert_called_once()
            surface.draw_scene.assert_not_called()
            surface.draw_sharp_partial.assert_called()
            surface.draw_sharp_scene.return_value = True
            self.view._draw_vector_page(0, scene)
            surface.draw_scene.assert_not_called()
        self.view._d2d_surface = None
        self.view._d2d_vector_paths.clear()

    def test_pan_outside_crop_uses_preview_without_reuploading_base_scene(self):
        from pdfeditor.gpu_raster import VectorPage

        detail = VectorPage(True, raster_scale=4, viewport=(0, 0, 100, 100))
        base = VectorPage(True, features=("image-downsample",))
        retained = Mock(closed=False)
        self.view._d2d_surface = Mock()
        self.view._d2d_vector_paths[0] = (detail, range(300), (), retained)
        for scale in (4, 8):
            with self.subTest(scale=scale), \
                    patch.object(self.view, "_vector_raster_scale", return_value=scale), \
                    patch.object(self.view, "_image_refinement_pending", return_value=True), \
                    patch.object(self.view, "_native_vector_draws") as upload, \
                    patch.object(self.view, "_draw_gpu_tiles") as draw_tiles:
                self.view._draw_vector_page(0, base)
                upload.assert_not_called()
                draw_tiles.assert_not_called()
        self.assertIs(self.view._d2d_vector_paths[0][3], retained)

    def test_mixed_scene_displays_gpu_tiles_without_sharpening_cpu_preview(self):
        from pdfeditor.gpu_raster import VectorPage

        scene = VectorPage(True, raster_scale=8, features=("gpu-mask", "cpu-island"))
        retained = Mock(closed=False)
        surface = Mock()
        surface.draw_sharp_scene.return_value = False
        surface.draw_scene_preview.return_value = False
        self.view._d2d_surface = surface
        self.view._d2d_vector_paths[0] = (scene, range(300), (), retained)
        with patch.object(self.view, "_vector_raster_scale", return_value=8), \
                patch.object(self.view, "_draw_gpu_tiles") as tiles:
            self.view._draw_vector_page(0, scene)
        tiles.assert_not_called()
        surface.draw_sharp_partial.assert_called_once()
        self.assertTrue(self.view._sharp_refine_timer.isActive())

    def test_gpu_zoom_uses_cached_preview_and_gpu_tiles_without_cpu_sharpening(self):
        from pdfeditor.gpu_raster import VectorPage

        scene = VectorPage(True, raster_scale=8, features=("rgb-transparency-approximation",))
        retained = Mock(closed=False)
        previous = Mock(closed=False)
        surface = Mock()
        surface.draw_sharp_scene.return_value = False
        surface.draw_scene_preview.side_effect = (False, True)
        self.view._d2d_surface = surface
        self.view._d2d_vector_paths[0] = (scene, range(300), (), retained)
        self.view._standby_gpu_scene = (0, (scene, range(300), (), previous))
        with patch.object(self.view, "_vector_raster_scale", return_value=8), \
                patch.object(self.view, "_draw_gpu_page_preview") as thumbnail, \
                patch.object(self.view, "_draw_gpu_tiles") as cpu_tiles:
            self.view._draw_vector_page(0, scene)
        thumbnail.assert_not_called()
        cpu_tiles.assert_not_called()
        surface.draw_scene_preview.assert_called_with(previous, self.view._retained_page_transform(0))
        surface.draw_sharp_partial.assert_not_called()
        self.assertTrue(self.view._sharp_refine_timer.isActive())
        surface.draw_sharp_scene.return_value = True
        surface.draw_scene_preview.reset_mock()
        self.view._draw_vector_page(0, scene)
        surface.draw_scene_preview.assert_not_called()
        surface.draw_sharp_partial.assert_not_called()

    def test_pending_gpu_scene_skips_cpu_tiles_until_preparation_fails(self):
        from pdfeditor.gpu_raster import VectorPage

        view = self.view
        view._d2d_requested = True
        view._vector_pages[0] = VectorPage(False, reason="GPU scene awaiting first frame")
        view._vector_refine_pages = [0]
        view._plan_tiles()
        self.assertFalse(view._pending)
        view._finish_failed_vector_refine(0, "unsupported test scene")
        view._plan_tiles()
        self.assertTrue(view._pending)

    def test_disabled_initial_preview_defers_cpu_until_gpu_fails(self):
        from pdfeditor.gpu_raster import VectorPage

        view = self.view
        view.set_gpu_cpu_preview(False)
        view._d2d_requested = view._d2d_hardware_requested = True
        surface = Mock()
        surface.info.driver = "hardware"
        view._d2d_surface = surface
        pending = VectorPage(False, reason="GPU scene awaiting first frame")
        view._previews.clear()
        with patch.object(view, "_gpu_vector_page", return_value=pending), \
                patch.object(self.doc, "render", wraps=self.doc.render) as render:
            view.render_document(self.doc, [0], 0)
            view._paint_gpu()
            render.assert_not_called()
            surface.draw_bitmap.assert_not_called()
            view._finish_failed_vector_refine(0, "unsupported test scene")
            view._paint_gpu()
            render.assert_not_called()
            view._render_next_tile()
            view._paint_gpu()
            render.assert_called_once()
            surface.draw_bitmap.assert_called_once()

    def test_initial_gpu_preview_waits_for_background_pixels(self):
        from concurrent.futures import Future
        from pdfeditor.gpu_raster import VectorPage

        view = self.view
        view._previews.clear()
        view._gpu_cpu_preview = True
        view._d2d_requested = view._d2d_hardware_requested = True
        surface = Mock()
        surface.info.driver = "hardware"
        view._d2d_surface = surface
        pending = VectorPage(False, reason="GPU scene awaiting first frame")
        job = Future()
        with (
            patch.object(view, "_gpu_vector_page", return_value=pending),
            patch("pdfeditor.sidebar_thumbnail_worker.submit", return_value=job) as submit,
            patch.object(self.doc, "render", wraps=self.doc.render) as render,
        ):
            view.render_document(self.doc, [0], 0)
            view._poll_initial_previews()
            submit.assert_not_called()
            with patch.object(view, "_initial_preview_route", return_value=b"c"):
                view._poll_initial_previews()
            submit.assert_called_once()
            view._paint_gpu()
            surface.draw_bitmap.assert_not_called()
            job.set_result((1, 1, 3, b"\xff\xff\xff"))
            view._poll_initial_previews()
            view._paint_gpu()
            surface.draw_bitmap.assert_called_once()
            render.assert_not_called()

    def test_initial_preview_gives_a_direct_gpu_scene_time_to_finish(self):
        from pdfeditor import reader_view
        from pdfeditor.gpu_raster import VectorPage

        view = self.view
        view._previews.clear()
        view._gpu_cpu_preview = True
        view._d2d_requested = view._d2d_hardware_requested = True
        pending = VectorPage(False, reason="GPU scene awaiting first frame")
        result = Path(self.directory.name) / "scene.pickle"
        result.with_suffix(".preview").write_bytes(b"g")
        with (
            patch.object(view, "_gpu_vector_page", return_value=pending),
            patch("pdfeditor.sidebar_thumbnail_worker.submit", return_value=None) as submit,
            patch("pdfeditor.reader_view.time.monotonic", return_value=10.0) as clock,
        ):
            view.render_document(self.doc, [0], 0)
            worker = dict(document=self.doc, generation=self.doc.render_generation,
                          page=0, result=str(result))
            with patch.object(view, "_vector_refine_job", worker):
                clock.return_value += reader_view.GPU_PREVIEW_PROBE_WAIT_SECONDS + 0.01
                view._poll_initial_previews()
            submit.assert_not_called()
            self.assertEqual(view._initial_preview_waiting[0], (10.0, b"g"))

            clock.return_value = 10.0 + reader_view.GPU_PREVIEW_DIRECT_WAIT_SECONDS + 0.01
            view._poll_initial_previews()
            submit.assert_called_once()
            self.assertFalse(view._initial_preview_timer.isActive())

    def test_gpu_page_stays_on_gpu_when_zoom_has_no_cached_bitmap(self):
        from pdfeditor.gpu_raster import VectorPage

        with patch.dict(os.environ, {"LEAFLET_DX12_TILES": "0"}):
            view = self.view
            view.set_gpu_cpu_preview(True)
            surface = Mock()
            surface.info.driver = "hardware"
            surface.draw_sharp_scene.return_value = False
            surface.draw_scene_preview.return_value = False
            view._d2d_surface = surface
            scene = VectorPage(True, features=("rgb-transparency-approximation",))
            retained = Mock(closed=False)
            view._vector_pages[0] = scene
            view._d2d_vector_paths[0] = (scene, range(300), (), retained)

            # The worker completes the first frame after the CPU preview.
            view._paint_gpu()
            surface.draw_bitmap.assert_called_once()
            self.assertNotIn(0, view._gpu_presented_pages)
            surface.draw_sharp_scene.return_value = True
            view._paint_gpu()
            self.assertIn(0, view._gpu_presented_pages)

            view._zoom_animation_timer.start(1000)
            view._paint_gpu()
            surface.draw_bitmap.assert_called_once()
            surface.draw_scene.assert_called_once()

    def test_animated_zoom_draws_small_retained_vector_scene_directly(self):
        from pdfeditor.gpu_raster import VectorPage

        view = self.view
        retained = Mock(closed=False)
        surface = Mock()
        surface.draw_scene_preview.return_value = True
        view._d2d_surface = surface
        view._zoom_animation_timer.start(1000)

        for features, commands, direct in (
                (("rust-compiler",), 270, True),
                (("rust-compiler", "gpu-mask"), 270, False),
                (("rust-compiler",), 1200, False)):
            with self.subTest(features=features, commands=commands):
                scene = VectorPage(True, features=features, compiled_packet=b"scene",
                                   command_count=commands)
                view._d2d_vector_paths[0] = (scene, range(commands), (), retained)
                surface.reset_mock()
                view._draw_vector_page(0, scene)
                if direct:
                    surface.draw_scene.assert_called_once_with(
                        retained, view._retained_page_transform(0), reuse_groups=True)
                    surface.draw_scene_preview.assert_not_called()
                else:
                    surface.draw_scene_preview.assert_called_once()
                    surface.draw_scene.assert_not_called()

    def test_larger_vector_zoom_requires_a_fast_frame_and_backs_off(self):
        from pdfeditor.gpu_raster import VectorPage

        with patch.dict(os.environ, {"LEAFLET_DX12_TILES": "0"}):
            view = self.view
            scene = VectorPage(True, features=("rust-compiler",),
                               compiled_packet=b"scene", command_count=1200)
            retained = Mock(closed=False)
            surface = Mock()
            surface.info.driver = "hardware"
            surface.draw_scene_preview.return_value = True
            view._d2d_surface = surface
            view._d2d_size = (view.viewport().size(), 1.0)
            view._d2d_vector_paths[0] = (scene, range(1200), (), retained)
            view._zoom_animation_timer.start(1000)

            view._draw_vector_page(0, scene)
            surface.draw_scene_preview.assert_called_once()
            view._record_zoom_vector_frame((retained,), .008)
            self.assertIs(view._draw_vector_page(0, scene), retained)
            surface.draw_scene.assert_called_once()
            view._record_zoom_vector_frame((retained,), .018)
            view._draw_vector_page(0, scene)
            self.assertEqual(surface.draw_scene_preview.call_count, 2)

    def test_gpu_preparation_status_tracks_open_and_navigation_only(self):
        from pdfeditor.gpu_raster import VectorPage

        view = self.view
        view._d2d_requested = True
        pending = VectorPage(False, reason="GPU scene awaiting first frame")
        ready = VectorPage(True, features=("image-downsample",))
        changes = []
        view.render_preparation_changed.connect(changes.append)
        # Opening on a new reader has no previously presented document.
        view._document = None
        with patch.object(view, "_gpu_vector_page", return_value=pending):
            view.render_document(self.doc, [0], 0)
            view._update_render_preparation()
        view._vector_pages[0] = ready
        view._update_render_preparation()
        self.assertEqual(changes, [True, False])

        view._sharp_pending_key = (0, object())
        view._vector_refine_pages = [0]
        view._update_render_preparation()
        self.assertEqual(changes, [True, False])
        with patch.object(view, "_gpu_vector_page", return_value=pending):
            view.render_document(self.doc, [1], 1)
            view._update_render_preparation()
        view._finish_failed_vector_refine(1, "unsupported test scene")
        view._update_render_preparation()
        self.assertEqual(changes, [True, False, True, False])

    def test_replacing_transparency_scene_preserves_gpu_overview(self):
        from pdfeditor.gpu_raster import VectorPage

        view = self.view
        surface = Mock()
        surface.retain_scene_overview.return_value = True
        surface.draw_scene_preview.return_value = True
        view._d2d_surface = surface
        scene = VectorPage(True, features=("rgb-transparency-approximation",))
        retained = Mock(closed=False)
        view._d2d_vector_paths[0] = (scene, range(1200), (), retained)

        view._discard_native_vector_page(0, preserve_overview=True)

        surface.retain_scene_overview.assert_called_once_with(retained)
        retained.close.assert_called_once()
        self.assertTrue(view._draw_cached_gpu_preview(0))
        surface.draw_scene_preview.assert_called_once_with(
            None, view._retained_page_transform(0))

    def test_return_to_retained_crop_draws_gpu_frame_before_cpu_preview(self):
        from pdfeditor.gpu_raster import VectorPage

        view = self.view
        view._apply_preview_zoom(8.0)
        view.stop_rendering()
        previous = VectorPage(True, raster_scale=view._vector_raster_scale(),
                              viewport=view._gpu_visible_region(0, padded=True))
        other = VectorPage(True, raster_scale=previous.raster_scale, viewport=(0, 0, 1, 1))
        old_native = (previous, range(300), (), Mock(closed=False))
        new_native = (other, range(300), (), Mock(closed=False))
        surface = Mock()
        view._d2d_surface = surface
        view._vector_viewport_pages[0] = other
        view._d2d_vector_paths[0] = new_native
        view._standby_gpu_scene = (0, old_native)
        view._vector_refine_pages = [0]
        surface.draw_sharp_scene.return_value = False
        self.assertIsNone(view._draw_standby_gpu_scene(0))
        self.assertEqual(view._standby_gpu_scene, (0, old_native))

        surface.draw_sharp_scene.return_value = True
        with patch.object(view, "_draw_vector_page") as draw_vector, \
                patch.object(view, "_draw_gpu_tiles") as draw_cpu_tiles:
            view._paint_gpu()
            draw_vector.assert_not_called()
            draw_cpu_tiles.assert_not_called()
        self.assertIs(view._vector_viewport_pages[0], previous)
        self.assertIs(view._d2d_vector_paths[0], old_native)
        self.assertFalse(view._vector_refine_pages)
        old_native[3].close.assert_not_called()

    def test_return_zoom_reuses_native_crop_identity(self):
        from pdfeditor.gpu_raster import VectorPage
        base = VectorPage(True, compiled_packet=b"base", command_count=1)
        crop = VectorPage(True, compiled_packet=b"crop", command_count=1,
                          viewport=(50, 50, 300, 400))
        surface = Mock()
        retained_crop, retained_base = Mock(closed=False), Mock(closed=False)
        surface.create_rust_scene.side_effect = [retained_crop, retained_base]
        with patch.object(self.view, "_d2d_surface", surface):
            self.view._vector_viewport_pages[0] = crop
            for scene in (crop, base, crop):
                self.view._native_vector_draws(0, scene)
            self.assertIs(self.view._d2d_vector_paths[0][3], retained_crop)
            self.assertIsNone(self.view._standby_gpu_scene)
            retained_crop.close.assert_not_called()
            retained_base.close.assert_called_once()

    def test_reduced_native_memory_budget_drops_standby_crop(self):
        from pdfeditor.gpu_raster import VectorPage

        view = self.view
        crop = VectorPage(True, raster_scale=8, viewport=(0, 0, 100, 100))
        retained = Mock()
        view._standby_gpu_scene = (0, (crop, range(300), (), retained))
        with patch('pdfeditor.render_memory.vector_gpu_budget', return_value=0), \
                patch.object(self.doc, 'stash_gpu_viewport_scene') as stash:
            view._trim_nearby_native_pages()
        stash.assert_called_once_with(0, crop)
        retained.close.assert_called_once()
        self.assertIsNone(view._standby_gpu_scene)

    def test_gpu_takeover_releases_only_the_uploaded_preview_tiles(self):
        from pdfeditor.gpu_raster import VectorPage

        view = self.view
        view._d2d_surface = Mock()
        view._vector_pages[0] = VectorPage(True)
        key = (0, 4.0, 0, 0)
        uploaded = Mock()
        view._d2d_tiles[key] = (1, uploaded)
        view._tiles[key] = (Mock(), Mock())
        with patch.object(view, "_draw_vector_page"):
            view._paint_gpu()

        uploaded.close.assert_called_once()
        self.assertNotIn(key, view._d2d_tiles)
        self.assertIn(key, view._tiles)

    def test_gpu_scene_registration_waits_until_zoom_or_pan_ends(self):
        from pdfeditor.gpu_raster import VectorPage

        scene = VectorPage(True)
        self.view._d2d_surface = Mock()
        for timer in (self.view._zoom_animation_timer, self.view._gpu_pan_idle_timer):
            with self.subTest(timer=timer):
                timer.start(1000)
                with patch.object(self.view, "_native_vector_draws") as upload:
                    self.view._draw_vector_page(0, scene)
                    upload.assert_not_called()
                timer.stop()
        self.assertEqual(self.view._d2d_surface.draw_bitmap.call_count, 2)

    @unittest.skipUnless(os.name == "nt", "Windows GPU staging")
    def test_zoom_300_crop_checks_native_upload_surface(self):
        import subprocess
        import time
        import pymupdf
        from pdfeditor import _path_packer as gpu
        from pdfeditor.gpu_raster import VectorPage
        from tests.test_native_scene_worker import WORKER, native_command
        from tests.test_rust_gpu_surface import _create_hidden_hwnd

        if not WORKER.is_file() or not gpu.probe_gpu_backend().available:
            self.skipTest("Native scene worker and GPU required")
        user32, hwnd = _create_hidden_hwnd()
        self.addCleanup(user32.DestroyWindow, hwnd)
        surface = gpu.GpuSurface(hwnd, 64, 64, 96.0)
        self.addCleanup(surface.close)
        root = Path(self.directory.name)
        source, result = root / "zoom.pdf", root / "zoom.result"
        with pymupdf.open() as doc:
            page = doc.new_page()
            stream = doc.get_new_xref()
            doc.update_object(stream, "<<>>")
            doc.update_stream(stream, b"0 .5 1 rg 10 10 m 70 15 l 30 70 l h f\n" * 8192)
            page.set_contents(stream)
            doc.save(source)
        subprocess.run(native_command() + [str(source), str(result), "--pack-images",
                       "--stream-resources"], check=True, capture_output=True, timeout=30)
        stage = surface.begin_staged_upload(str(result))
        self.assertIsNotNone(stage)
        try:
            deadline = time.monotonic() + 10
            while not stage.uploaded and not stage.done() and time.monotonic() < deadline:
                time.sleep(.005)
            stage.seal()
            while not stage.done() and time.monotonic() < deadline:
                time.sleep(.005)
            self.assertTrue(stage.done())
            self.assertGreater(stage.uploaded, 0)
            self.view.zoom = 3.0
            region = self.view._gpu_visible_region(0, padded=True)
            scale = self.view._vector_raster_scale()
            scene = VectorPage(True, raster_scale=scale, viewport=region)
            process, reader = Mock(returncode=0), Mock()
            process.poll.return_value = 0
            reader.done.return_value = True
            reader.take.return_value = (scene, None)
            job = dict(document=self.doc, generation=self.doc.render_generation,
                       page=0, scale=scale, viewport=region, result_reader=reader, gpu_stage=stage)
            with patch.object(self.view, "_d2d_surface", surface):
                self.view._poll_vector_refine_job(process, job)
                self.assertIs(stage.surface, surface)
                self.assertIs(self.view._display_vector_scene(0), scene)
        finally:
            stage.close()

    def test_completed_gpu_crop_is_applied_during_pan(self):
        from pdfeditor.gpu_raster import VectorPage

        region = self.view._gpu_visible_region(0, padded=True)
        scale = self.view._vector_raster_scale()
        scene = VectorPage(True, raster_scale=scale, viewport=region)
        process = Mock(returncode=0)
        process.poll.return_value = 0
        reader = Mock()
        reader.done.return_value = True
        reader.take.return_value = (scene, None)
        job = dict(document=self.doc, generation=self.doc.render_generation,
                   page=0, scale=scale, viewport=region, result_reader=reader)
        self.view._vector_refine_process = process
        self.view._vector_refine_job = job
        self.view._gpu_pan_idle_timer.start(1000)
        self.view._poll_vector_refine_job(process, job)
        reader.take.assert_called_once()
        self.assertIs(self.view._display_vector_scene(0), scene)

    def test_visible_sharp_refinement_can_replace_only_background_work(self):
        from pdfeditor.gpu_raster import VectorPage

        view = self.view
        surface = Mock()
        surface.draw_sharp_scene.return_value = False
        surface.draw_scene_preview.return_value = False
        surface.draw_sharp_partial.return_value = True
        surface.request_sharp_scene.return_value = True
        retained = Mock(closed=False)
        scene = VectorPage(True, features=("rgb-transparency-approximation",))
        view._d2d_surface = surface
        view._d2d_vector_paths[0] = (scene, range(300), (), retained)
        view._gpu_presented_pages.add(0)
        view._sharp_events.start()
        try:
            with patch.object(view, "_native_vector_draws", return_value=range(300)):
                surface.sharp_margin_pending.return_value = False
                view._draw_vector_page(0, scene)
                self.assertFalse(view._sharp_refine_timer.isActive())
                view._start_sharp_refine()
                surface.request_sharp_scene.assert_not_called()

                surface.sharp_margin_pending.return_value = True
                view._draw_vector_page(0, scene)
                self.assertTrue(view._sharp_refine_timer.isActive())
                view._start_sharp_refine()
                surface.request_sharp_scene.assert_called_once()
                surface.draw_scene.assert_not_called()
        finally:
            view._cancel_sharp_refine()
            view._d2d_surface = None
            view._d2d_vector_paths.clear()

    def test_poster_renders_sharp_once_after_pending_image_replacement(self):
        from dataclasses import replace
        from pdfeditor.gpu_raster import VectorPage
        scene = VectorPage(True, features=('gpu-mask', 'image-downsample'), raster_scale=1.)
        retained = Mock(closed=False)
        surface = Mock()
        surface.draw_sharp_scene.return_value = False
        surface.draw_scene_preview.return_value = True
        surface.request_sharp_scene.return_value = True
        self.view.preview_zoom(8.)
        self.view._d2d_surface = surface
        self.view._d2d_vector_paths[0] = (scene, range(300), (), retained)
        self.view._vector_refine_pages = [0]
        with patch.object(self.view, '_native_vector_draws', return_value=range(300)):
            # Both the queued and running preparation must avoid composing the
            # lower-resolution images into an atlas that will be thrown away.
            for running in (False, True):
                if running:
                    self.view._vector_refine_pages.clear()
                    self.view._vector_refine_job = dict(document=self.doc,
                        generation=self.doc.render_generation, page=0, scale=8.)
                self.view._draw_vector_page(0, scene)
                self.view._start_sharp_refine()
                surface.draw_scene.assert_not_called()
                surface.request_sharp_scene.assert_not_called()
                self.assertNotIn(0, self.view._sharp_attempted)
            # A replacement at the requested resolution starts one exact job.
            self.view._vector_refine_job = None
            scene = replace(scene, raster_scale=8.)
            self.view._d2d_vector_paths[0] = (scene, range(300), (), retained)
            self.view._draw_vector_page(0, scene)
            self.view._start_sharp_refine()
            self.view._start_sharp_refine()
            surface.request_sharp_scene.assert_called_once()
        self.view._d2d_surface = None
        self.view._d2d_vector_paths.clear()

    def test_failed_image_replacement_allows_sharp_lower_resolution_scene(self):
        from pdfeditor.gpu_raster import VectorPage
        scene = VectorPage(True, features=('image-downsample',), raster_scale=1.)
        retained = Mock(closed=False)
        surface = Mock()
        surface.request_sharp_scene.return_value = True
        self.view.preview_zoom(8.)
        self.view._d2d_surface = surface
        self.view._d2d_vector_paths[0] = (scene, range(300), (), retained)
        self.view._vector_refine_pages.clear()
        self.view._vector_refine_job = None
        self.view._start_sharp_refine()
        surface.request_sharp_scene.assert_called_once()
        self.view._d2d_surface = None
        self.view._d2d_vector_paths.clear()

    def test_poster_failed_refinement_leaves_preview_and_replays_vectors(self):
        from pdfeditor.gpu_raster import VectorPage
        scene = VectorPage(True, features=('gpu-mask',))
        retained = Mock(closed=False)
        surface = Mock()
        surface.draw_sharp_scene.return_value = False
        surface.draw_scene_preview.return_value = True
        surface.request_sharp_scene.return_value = False
        self.view._d2d_surface = surface
        self.view._d2d_vector_paths[0] = (scene, range(300), (), retained)
        with patch.object(self.view, '_native_vector_draws', return_value=range(300)):
            self.view._draw_vector_page(0, scene)
            self.view._start_sharp_refine()
            self.view._draw_vector_page(0, scene)
            surface.draw_scene.assert_called_once()
            self.view._cancel_sharp_refine()
            self.assertFalse(self.view._sharp_attempted)
            self.view._draw_vector_page(0, scene)
            self.assertTrue(self.view._sharp_refine_timer.isActive())
            surface.request_sharp_scene.return_value = True
            self.view._start_sharp_refine()
            surface.sharp_status.return_value = 0
            self.view._on_sharp_event()
            self.view._draw_vector_page(0, scene)
            self.assertEqual(surface.draw_scene.call_count, 2)
        self.view._d2d_surface = None
        self.view._d2d_vector_paths.clear()

    def test_gpu_image_scene_refreshes_for_zoom_quality(self):
        self.view._render_mode = "gpu"
        from pdfeditor.gpu_raster import VectorImage, VectorPage

        low = VectorPage(
            True,
            items=(VectorImage(
                bytes((0, 0, 0, 255)) * 4, 2, 2, 8,
                (200, 0, 0, 200, 0, 0)),),
            features=("image", "image-downsample"),
            raster_scale=1.0)
        high = VectorPage(
            True,
            items=(VectorImage(
                bytes((0, 0, 0, 255)) * 16, 4, 4, 16,
                (200, 0, 0, 200, 0, 0)),),
            features=("image", "image-downsample"),
            raster_scale=2.0)
        low_bitmap = Mock(closed=False)
        high_bitmap = Mock(closed=False)
        surface = Mock()
        surface.create_bitmap_bgra.side_effect = (low_bitmap, high_bitmap)
        surface.info.driver = "hardware"
        self.view._d2d_surface = surface
        self.view._d2d_requested = True
        self.view._vector_pages[0] = low
        ratio = max(1.0, self.view.viewport().devicePixelRatioF())
        self.view._d2d_size = (self.view.viewport().size(), ratio)
        self.view._paint_gpu()

        with patch.object(self.doc, "gpu_vector_page", return_value=high) as vector_page:
            self.view.preview_zoom(2)
            self.view._paint_gpu()
            vector_page.assert_not_called()
            self.assertTrue(self.view._vector_refine_timer.isActive())
            self.view._vector_refine_timer.stop()
            self.view._refresh_vector_page_for_zoom(0)
            self.view._paint_gpu()

        from pdfeditor.reader_view import FORCED_GPU_SCENE_TIMEOUT_SECONDS
        vector_page.assert_called_once_with(
            0, 2.0, timeout_seconds=FORCED_GPU_SCENE_TIMEOUT_SECONDS)
        self.assertIs(self.view._vector_pages[0], high)
        self.assertEqual(surface.create_bitmap_bgra.call_args.args[1:3], (4, 4))
        low_bitmap.close.assert_called_once_with()

        self.view._d2d_surface = None
        self.view._d2d_vector_paths.clear()
        self.view._d2d_requested = False

    def test_zoom_keeps_existing_gpu_scene_when_refresh_times_out(self):
        self.view._render_mode = "gpu"
        from pdfeditor.gpu_raster import VectorImage, VectorPage

        low = VectorPage(
            True,
            items=(VectorImage(
                bytes((0, 0, 0, 255)) * 4, 2, 2, 8,
                (200, 0, 0, 200, 0, 0)),),
            features=("image", "image-downsample"),
            raster_scale=1.0)
        timed_out = VectorPage(
            False, reason="GPU scene time budget exceeded",
            raster_scale=2.0)
        bitmap = Mock(closed=False)
        surface = Mock()
        surface.create_bitmap_bgra.return_value = bitmap
        surface.info.driver = "hardware"
        self.view._d2d_surface = surface
        self.view._d2d_requested = True
        self.view._vector_pages[0] = low
        ratio = max(1.0, self.view.viewport().devicePixelRatioF())
        self.view._d2d_size = (self.view.viewport().size(), ratio)

        self.view._paint_gpu()
        with patch.object(
                self.doc, "gpu_vector_page",
                return_value=timed_out) as vector_page:
            self.view.preview_zoom(2)
            self.view._paint_gpu()
            vector_page.assert_not_called()
            self.view._vector_refine_timer.stop()
            self.view._refresh_vector_page_for_zoom(0)
            self.view._paint_gpu()

        from pdfeditor.reader_view import FORCED_GPU_SCENE_TIMEOUT_SECONDS
        vector_page.assert_called_once_with(
            0, 2.0, timeout_seconds=FORCED_GPU_SCENE_TIMEOUT_SECONDS)
        self.assertIs(self.view._vector_pages[0], low)
        bitmap.close.assert_not_called()
        self.assertEqual(self.view.rasterization_device(0), "GPU")

        self.view._d2d_surface = None
        self.view._d2d_vector_paths.clear()
        self.view._d2d_requested = False

    def test_forced_gpu_mode_uses_longer_scene_budget(self):
        from pdfeditor import reader_view

        self.view._render_mode = "gpu"
        self.assertEqual(
            self.view._gpu_scene_timeout_seconds(),
            reader_view.FORCED_GPU_SCENE_TIMEOUT_SECONDS)

    def test_auto_gpu_mode_uses_interactive_scene_budget(self):
        from pdfeditor import reader_view

        self.view._render_mode = "auto"
        self.assertEqual(
            self.view._gpu_scene_timeout_seconds(),
            reader_view.GPU_SCENE_TIMEOUT_SECONDS)

    def test_auto_complex_scene_defers_extraction_and_queues_worker(self):
        from pdfeditor.gpu_raster import VectorPage

        self.view._render_mode = "auto"
        with patch.object(
                self.doc, "cached_gpu_vector_page", return_value=None), \
                patch.object(
                    self.doc, "gpu_scene_complexity",
                    return_value=(5000, 1000)), \
                patch.object(self.doc, "gpu_vector_page") as vector_page:
            scene = self.view._gpu_vector_page(self.doc, 0)
        vector_page.assert_not_called()
        self.assertFalse(scene.supported)
        self.assertEqual(scene.features, ("deferred-scene",))

        self.view._vector_pages[0] = scene
        self.view._schedule_vector_refine(1000)
        self.view._vector_refine_timer.stop()
        self.assertEqual(self.view._vector_refine_pages, [0])

    def test_showing_deferred_page_schedules_background_gpu_scene(self):
        from pdfeditor.gpu_raster import VectorPage

        self.view._render_mode = "auto"
        self.view._d2d_requested = True
        self.view._vector_pages[0] = VectorPage(
            False, reason="GPU scene deferred by complexity probe",
            features=("deferred-scene",))
        self.view.hide()
        self.app.processEvents()
        with patch.object(
                self.view, "_schedule_vector_refine") as schedule:
            self.view.show()
            self.app.processEvents()
        schedule.assert_called()

    def test_completed_worker_installs_and_swaps_supported_scene(self):
        from pdfeditor.gpu_raster import VectorPage, VectorPath

        scene = VectorPage(True, (VectorPath(
            (("move", 10, 10), ("line", 20, 20)),
            stroke_argb=0xff000000),))
        process = Mock(returncode=0)
        process.poll.return_value = 0
        directory = tempfile.mkdtemp(prefix="spdf-worker-test-")
        result = Path(directory) / "scene.pickle"
        with result.open("wb") as stream:
            pickle.dump(scene, stream)
        self.view._vector_pages[0] = VectorPage(
            False, reason="GPU scene deferred by complexity probe",
            features=("deferred-scene",))
        self.view._vector_refine_process = process
        self.view._vector_refine_job = {
            "document": self.doc,
            "generation": self.doc.render_generation,
            "page": 0,
            "scale": self.view._vector_raster_scale(),
            "directory": directory,
            "result": str(result),
            "deadline": 0,
        }

        self.finish_worker_result()

        installed = self.view._vector_pages[0]
        self.assertEqual(installed, scene)
        self.assertIs(
            self.doc.cached_gpu_vector_page(
                0, self.view._vector_raster_scale()), installed)
        self.assertFalse(Path(directory).exists())

    def test_failed_worker_finishes_pending_diagnostic(self):
        from pdfeditor.gpu_raster import VectorPage
        self.view._d2d_requested = True
        self.view._vector_pages[0] = VectorPage(
            False, reason="GPU scene deferred by complexity probe")
        process = Mock(returncode=1)
        process.poll.return_value = 1
        directory = tempfile.mkdtemp(prefix="spdf-worker-test-")
        self.view._vector_refine_process = process
        self.view._vector_refine_job = {
            "document": self.doc, "generation": self.doc.render_generation,
            "page": 0, "scale": self.view._vector_raster_scale(),
            "directory": directory, "result": str(Path(directory) / "missing"),
        }
        self.finish_worker_result()
        self.assertEqual(self.view.render_diagnostic(0)["mode"], "fallback")
        self.assertEqual(self.view.render_diagnostic(0)["reason"], "GPU scene worker exited (1)")
        self.assertFalse(Path(directory).exists())

    def test_failed_worker_keeps_specific_compiler_or_result_failure(self):
        from pdfeditor.gpu_raster import VectorPage
        cases = (
            (pickle.dumps(VectorPage(False, reason='unsupported Rust GPU scene: native MuPDF version mismatch')),
             'unsupported Rust GPU scene: native MuPDF version mismatch'),
            (pickle.dumps(VectorPage(False, reason='GPU scene time budget exceeded')),
             'GPU scene preparation failed: GPU scene time budget exceeded'),
            (b'LFSW\x01\0\0\0bad', 'GPU scene result could not be read: truncated native worker header'),
            (pickle.dumps(None), 'GPU scene worker returned invalid result'),
            (None, 'GPU scene worker returned no result'),
        )
        for payload, expected in cases:
            with self.subTest(expected=expected):
                self.view._d2d_requested = True
                self.view._vector_pages[0] = VectorPage(False, reason='GPU scene awaiting first frame')
                process = Mock(returncode=0)
                process.poll.return_value = 0
                directory = tempfile.mkdtemp(prefix='spdf-worker-test-')
                result = Path(directory) / 'result.bin'
                if payload is not None:
                    result.write_bytes(payload)
                self.view._vector_refine_process = process
                self.view._vector_refine_job = {
                    'document': self.doc, 'generation': self.doc.render_generation,
                    'page': 0, 'scale': self.view._vector_raster_scale(),
                    'directory': directory, 'result': str(result),
                }
                self.finish_worker_result()
                self.assertEqual(self.view.render_diagnostic(0)['reason'], expected)
                self.assertFalse(Path(directory).exists())

    def test_failed_image_refinement_keeps_usable_scene(self):
        from pdfeditor.gpu_raster import VectorPage
        scene = VectorPage(True)
        self.view._vector_pages[0] = scene
        self.view._finish_failed_vector_refine(0)
        self.assertIs(self.view._vector_pages[0], scene)

    def test_failed_viewport_image_worker_repaints_previous_scene(self):
        from pdfeditor.gpu_raster import VectorPage
        self.view.zoom = 8.
        previous = VectorPage(True, features=('image-downsample',), raster_scale=1.)
        self.view._vector_pages[0] = previous
        directory = tempfile.mkdtemp(prefix='spdf-worker-test-')
        result = Path(directory) / 'scene.pickle'
        result.write_bytes(pickle.dumps(VectorPage(False, reason='GPU image preparation failed')))
        self.view._vector_refine_process = Mock(returncode=0, poll=Mock(return_value=0))
        self.view._vector_refine_job = dict(document=self.doc,
            generation=self.doc.render_generation, page=0, scale=8.,
            viewport=self.view._gpu_visible_region(0, padded=True),
            directory=directory, result=str(result), deadline=0)
        self.view._vector_refine_attempted.add((self.doc.render_generation, 0, 8.,
            self.view._vector_refine_job['viewport']))
        with patch.object(self.view.viewport(), 'update') as update:
            self.finish_worker_result()
            update.assert_called_once()
        self.assertIs(self.view._vector_pages[0], previous)
        self.assertFalse(self.view._image_refinement_pending(0, previous))

    def test_zoom_does_not_cancel_running_scene_worker(self):
        process = Mock()
        process.poll.return_value = None
        self.view._vector_refine_process = process
        self.view._vector_refine_job = None
        self.view.preview_zoom(2)
        process.terminate.assert_not_called()
        self.view._vector_refine_process = None

    def test_completed_refinement_does_not_replace_stale_page_or_scale(self):
        from pdfeditor.gpu_raster import VectorPage
        for stale_generation in (True, False):
            with self.subTest(stale_generation=stale_generation):
                old = VectorPage(True, features=("image-downsample",), raster_scale=1)
                fresh = VectorPage(True, features=("image-downsample",), raster_scale=2)
                directory = tempfile.mkdtemp(prefix="spdf-worker-test-")
                result = Path(directory) / "scene.pickle"
                result.write_bytes(pickle.dumps(fresh))
                process = Mock(returncode=0)
                process.poll.return_value = 0
                self.view.zoom = 1
                self.view._vector_pages[0] = old
                self.view._vector_refine_process = process
                self.view._vector_refine_job = {
                    "document": self.doc, "generation": self.doc.render_generation + int(stale_generation),
                    "page": 0, "scale": 2, "directory": directory,
                    "result": str(result), "deadline": 0}
                with patch.object(self.doc, "install_gpu_vector_page") as install:
                    self.finish_worker_result()
                self.assertIs(self.view._vector_pages[0], old)
                self.assertEqual(install.call_count, 0 if stale_generation else 1)
                self.assertFalse(Path(directory).exists())

    def test_stroked_clip_path_is_widened_then_pushed_on_gpu(self):
        from pdfeditor.gpu_raster import ClipPop, ClipStrokePush, VectorPage

        style = (1, 1, 1, 2, 10.0, 0.5, (1.5, 0.75))
        clip = ClipStrokePush(
            (("move", 20, 20), ("line", 120, 20)), 4.0, style)
        scene = VectorPage(True, items=(clip, ClipPop()))
        source = Mock(closed=False)
        native_style = Mock(closed=False)
        widened = Mock(closed=False)
        surface = Mock()
        surface.create_path.return_value = source
        surface.create_stroke_style.return_value = native_style
        surface.create_stroked_path.return_value = widened
        self.view._d2d_surface = surface
        ratio = max(1.0, self.view.viewport().devicePixelRatioF())
        self.view._d2d_size = (self.view.viewport().size(), ratio)
        self.view._d2d_requested = True
        self.view._vector_pages[0] = scene

        self.view._paint_gpu()
        surface.create_path.assert_called_once_with(clip.commands)
        surface.create_stroke_style.assert_called_once_with(style)
        surface.create_stroked_path.assert_called_once_with(
            source, 4.0, native_style)
        surface.push_clip_path.assert_called_once_with(widened)
        surface.pop_clip.assert_called_once_with()

        self.view._d2d_surface = None
        self.view._d2d_vector_paths.clear()
        self.view._d2d_requested = False

    def test_blended_scene_uses_explicit_composite_groups(self):
        from pdfeditor.gpu_raster import GroupPush, GroupPop, VectorPage
        scene = VectorPage(True, items=(
            GroupPush(1), GroupPush(.5, 9), GroupPop(),
            GroupPush(.5, 12), GroupPop(), GroupPush(.5, 13), GroupPop(),
            GroupPush(.5, 14), GroupPop(), GroupPush(.5, 15), GroupPop(), GroupPop()))
        surface = Mock()
        self.view._d2d_surface = surface
        ratio = max(1.0, self.view.viewport().devicePixelRatioF())
        self.view._d2d_size = (self.view.viewport().size(), ratio)
        self.view._d2d_requested = True
        self.view._vector_pages[0] = scene
        self.view._paint_gpu()
        self.assertEqual([call.args for call in
            surface.begin_composite_group.call_args_list],
            [(0, 1, False, True), (9, .5, False, True), (12, .5, False, True),
             (13, .5, False, True), (14, .5, False, True), (15, .5, False, True)])
        self.assertEqual(surface.end_composite_group.call_count, 6)
        surface.push_opacity_layer.assert_not_called()
        surface.create_bitmap_bgra.assert_not_called()
        self.view._d2d_surface = None
        self.view._d2d_vector_paths.clear()
        self.view._d2d_requested = False

    def test_blended_scene_only_captures_clip_crossing_target_switch(self):
        from pdfeditor.gpu_raster import (ClipPush, ClipStrokePush, ClipPop,
                                         GroupPush, GroupPop, VectorPage)
        commands = (("move", 0, 0), ("line", 50, 0), ("line", 50, 50), ("close",))
        scene = VectorPage(True, items=(
            GroupPush(1), ClipPush(commands, transform=(1, 0, 0, 1, 10, 20)),
            GroupPush(.5, 9), ClipStrokePush(commands, 2.0), ClipPop(),
            GroupPop(), ClipPop(), GroupPop()))
        surface = Mock()
        self.view._d2d_surface = surface
        ratio = max(1.0, self.view.viewport().devicePixelRatioF())
        self.view._d2d_size = (self.view.viewport().size(), ratio)
        self.view._d2d_requested = True
        self.view._vector_pages[0] = scene
        try:
            self.view._paint_gpu()
            events = [call[0] for call in surface.mock_calls if call[0] in (
                "begin_clip_group", "end_clip_group", "begin_composite_group",
                "end_composite_group")]
            self.assertEqual(events, ["begin_composite_group", "begin_clip_group",
                "begin_composite_group", "end_composite_group",
                "end_clip_group", "end_composite_group"])
            surface.create_stroked_path.assert_called_once()
            surface.push_clip_path.assert_called_once()
            surface.pop_clip.assert_called_once()
        finally:
            self.view._d2d_surface = None
            self.view._d2d_vector_paths.clear()
            self.view._d2d_requested = False

    def test_blended_scene_keeps_unrelated_clip_as_native_layer(self):
        from pdfeditor.gpu_raster import (ClipPop, ClipPush, GroupPop,
                                         GroupPush, VectorPage, VectorPath)
        commands = (("move", 0, 0), ("line", 50, 0),
                    ("line", 50, 50), ("close",))
        drawing = VectorPath(commands, fill_argb=0xff0080ff)
        scene = VectorPage(True, items=(
            GroupPush(.5, 9), drawing, GroupPop(),
            ClipPush(commands), drawing, ClipPop()))
        path = Mock(closed=False)
        surface = Mock()
        surface.create_path.return_value = path
        self.view._d2d_surface = surface
        self.view._d2d_requested = True
        self.view._vector_pages[0] = scene
        ratio = max(1.0, self.view.viewport().devicePixelRatioF())
        self.view._d2d_size = (self.view.viewport().size(), ratio)
        try:
            self.view._paint_gpu()
            surface.begin_composite_group.assert_called_once_with(9, .5, False, True)
            surface.push_clip_path.assert_called_once_with(path)
            surface.pop_clip.assert_called_once_with()
            surface.begin_clip_group.assert_not_called()
            surface.end_clip_group.assert_not_called()
        finally:
            self.view._d2d_surface = None
            self.view._d2d_vector_paths.clear()
            self.view._d2d_requested = False

    def test_knockout_group_is_forwarded_to_direct2d(self):
        from pdfeditor.gpu_raster import GroupPop, GroupPush, VectorPage

        scene = VectorPage(
            True, items=(GroupPush(1, 0, True, True), GroupPop()))
        surface = Mock()
        self.view._d2d_surface = surface
        self.view._d2d_requested = True
        self.view._vector_pages[0] = scene
        ratio = max(1.0, self.view.viewport().devicePixelRatioF())
        self.view._d2d_size = (self.view.viewport().size(), ratio)

        self.view._paint_gpu()

        surface.begin_composite_group.assert_called_once_with(0, 1, True, True)
        self.view._d2d_surface = None
        self.view._d2d_vector_paths.clear()
        self.view._d2d_requested = False

    def test_supported_image_scene_uploads_bitmap_and_preserves_transform(self):
        from pdfeditor.gpu_raster import VectorImage, VectorPage

        image = VectorImage(
            bytes((0, 0, 255, 255)) * 4, 2, 2, 8,
            (100, 0, 0, 80, 25, 35), .75)
        scene = VectorPage(True, items=(image,))
        bitmap = Mock(closed=False)
        surface = Mock()
        surface.create_bitmap_bgra.return_value = bitmap
        self.view._d2d_surface = surface
        ratio = max(1.0, self.view.viewport().devicePixelRatioF())
        self.view._d2d_size = (self.view.viewport().size(), ratio)
        self.view._d2d_requested = True
        self.view._vector_pages[0] = scene

        self.view._paint_gpu()
        surface.create_bitmap_bgra.assert_called_once_with(
            image.pixels, 2, 2, 8)
        surface.draw_bitmap.assert_called_once_with(
            bitmap, 0, 0, 1, 1, .75, interpolate=True)
        transform = surface.set_transform.call_args_list[-2].args
        page_transform = surface.set_transform.call_args_list[-1].args
        self.assertEqual(transform[:4], image.transform[:4])
        self.assertEqual(transform[4] - page_transform[4], image.transform[4])
        self.assertEqual(transform[5] - page_transform[5], image.transform[5])
        self.view._plan_tiles()
        self.assertFalse(self.view._pending)

        self.view._d2d_surface = None
        self.view._d2d_vector_paths.clear()
        self.view._d2d_requested = False

    def test_gradient_scene_uses_direct2d_gradient_fill(self):
        from pdfeditor.gpu_raster import VectorLinearGradient, VectorPage

        gradient = VectorLinearGradient(
            (("move", 0, 0), ("line", 100, 0),
             ("line", 100, 80), ("close",)),
            (0, 0), (100, 0),
            ((0.0, 0xffff0000), (1.0, 0xff0000ff)))
        scene = VectorPage(
            True, items=(gradient,),
            features=("gradient-primitive", "shading", "vector-shading"))
        path = Mock(closed=False)
        surface = Mock()
        surface.create_path.return_value = path
        self.view._d2d_surface = surface
        ratio = max(1.0, self.view.viewport().devicePixelRatioF())
        self.view._d2d_size = (self.view.viewport().size(), ratio)
        self.view._d2d_requested = True
        self.view._vector_pages[0] = scene

        self.view._paint_gpu()

        surface.create_path.assert_called_once_with(
            gradient.commands, even_odd=False)
        surface.fill_linear_gradient.assert_called_once_with(
            path, gradient.start, gradient.end, gradient.stops)
        surface.fill_path.assert_not_called()
        self.assertEqual(self.view._rasterized_pages[0], "GPU")

        self.view._d2d_surface = None
        self.view._d2d_vector_paths.clear()
        self.view._d2d_requested = False

    def test_repeated_glyphs_share_geometry_and_one_realized_group(self):
        from pdfeditor.gpu_raster import VectorPage, VectorPath

        commands = (("move", 0, 0), ("line", 1, 0),
                    ("line", 1, 1), ("close",))
        glyphs = tuple(VectorPath(
            commands, fill_argb=0xff202020,
            transform=(12, 0, 0, 12, x, 40), groupable=True)
                       for x in (20, 40, 60))
        scene = VectorPage(True, glyphs, items=glyphs)
        path = Mock(closed=False)
        group = Mock(closed=False)
        surface = Mock()
        surface.create_path.return_value = path
        surface.create_geometry_group.return_value = group
        self.view._d2d_surface = surface
        self.view._d2d_requested = True
        self.view._vector_pages[0] = scene
        ratio = max(1.0, self.view.viewport().devicePixelRatioF())
        self.view._d2d_size = (self.view.viewport().size(), ratio)

        self.view._paint_gpu()
        surface.create_path.assert_called_once_with(commands, even_odd=False)
        surface.create_geometry_group.assert_called_once_with(
            [(path, glyph.transform) for glyph in glyphs], even_odd=False)
        surface.fill_path.assert_called_once_with(group, 0xff202020)
        self.assertEqual(surface.set_transform.call_args_list[-2].args[:4],
                         (1.0, 0.0, 0.0, 1.0))

        self.view._d2d_surface = None
        self.view._d2d_vector_paths.clear()
        self.view._d2d_requested = False

    def test_clip_scene_pushes_and_pops_native_layer_in_order(self):
        from pdfeditor.gpu_raster import (ClipPop, ClipPush, VectorPage,
                                          VectorPath)

        commands = (("move", 0, 0), ("line", 100, 0),
                    ("line", 100, 80), ("close",))
        clip = ClipPush(commands, transform=(1, 0, 0, 1, 20, 30))
        drawing = VectorPath(commands, fill_argb=0xff0080ff)
        scene = VectorPage(True, (drawing,),
                           items=(clip, drawing, ClipPop()))
        clip_path = Mock(closed=False)
        surface = Mock()
        surface.create_path.return_value = clip_path
        calls = []
        surface.push_clip_path.side_effect = \
            lambda path: calls.append(("push", path))
        surface.fill_path.side_effect = \
            lambda path, color: calls.append(("fill", path, color))
        surface.pop_clip.side_effect = lambda: calls.append(("pop",))
        self.view._d2d_surface = surface
        self.view._d2d_requested = True
        self.view._vector_pages[0] = scene
        ratio = max(1.0, self.view.viewport().devicePixelRatioF())
        self.view._d2d_size = (self.view.viewport().size(), ratio)

        self.view._paint_gpu()
        self.assertEqual(calls, [
            ("push", clip_path),
            ("fill", clip_path, 0xff0080ff),
            ("pop",),
        ])

        self.view._d2d_surface = None
        self.view._d2d_vector_paths.clear()
        self.view._d2d_requested = False

    def test_auto_gpu_scene_uses_axis_clip_for_simple_rectangle(self):
        from pdfeditor.gpu_raster import (ClipPop, ClipPush, VectorPage,
                                          VectorPath)

        commands = (("move", 10, 20), ("line", 90, 20),
                    ("line", 90, 70), ("line", 10, 70), ("close",))
        drawing = VectorPath(commands, fill_argb=0xff0080ff)
        scene = VectorPage(True, items=(ClipPush(commands), drawing, ClipPop()))
        path = Mock(closed=False)
        surface = Mock()
        surface.create_path.return_value = path
        self.view._d2d_surface = surface
        self.view._render_mode = "auto"
        try:
            draws = self.view._native_vector_draws(0, scene)
            self.assertEqual(draws[0], (
                "rect_clip_push", path, None, (10.0, 20.0, 90.0, 70.0)))
            self.assertEqual(draws[-1], ("rect_clip_pop", None))
        finally:
            self.view._d2d_surface = None
            self.view._d2d_vector_paths.clear()

    def test_transparency_group_uses_opacity_layer_in_order(self):
        from pdfeditor.gpu_raster import (GroupPop, GroupPush, VectorPage,
                                          VectorPath)

        commands = (("move", 0, 0), ("line", 100, 0),
                    ("line", 100, 80), ("close",))
        drawing = VectorPath(commands, fill_argb=0xff0080ff)
        scene = VectorPage(
            True, (drawing,),
            items=(GroupPush(0.6), drawing, GroupPop()))
        path = Mock(closed=False)
        surface = Mock()
        surface.create_path.return_value = path
        calls = []
        surface.push_opacity_layer.side_effect = \
            lambda opacity: calls.append(("push-group", opacity))
        surface.fill_path.side_effect = \
            lambda resource, color: calls.append(("fill", resource, color))
        surface.pop_layer.side_effect = lambda: calls.append(("pop-group",))
        self.view._d2d_surface = surface
        self.view._d2d_requested = True
        self.view._vector_pages[0] = scene
        ratio = max(1.0, self.view.viewport().devicePixelRatioF())
        self.view._d2d_size = (self.view.viewport().size(), ratio)

        self.view._paint_gpu()
        self.assertEqual(calls, [
            ("push-group", 0.6),
            ("fill", path, 0xff0080ff),
            ("pop-group",),
        ])

        self.view._d2d_surface = None
        self.view._d2d_vector_paths.clear()
        self.view._d2d_requested = False

    def test_soft_mask_captures_then_applies_before_page_drawing(self):
        from pdfeditor.gpu_raster import (ClipPop, MaskBegin, MaskEnd,
                                          VectorPage, VectorPath)

        commands = (("move", 0, 0), ("line", 100, 0),
                    ("line", 100, 80), ("close",))
        mask_path = VectorPath(commands, fill_argb=0xffffffff)
        content = VectorPath(commands, fill_argb=0xffff0000)
        scene = VectorPage(
            True, (mask_path, content),
            items=(MaskBegin((0, 0, 100, 80), True, 0xff000000),
                   mask_path, MaskEnd(), content, ClipPop()),
            features=("soft-mask", "vector"))
        path = Mock(closed=False)
        surface = Mock()
        surface.create_path.return_value = path
        calls = []
        surface.begin_composite_mask.side_effect = lambda *args: calls.append(
            ("begin-mask", *args))
        surface.fill_path.side_effect = lambda resource, color: calls.append(
            ("fill", resource, color))
        surface.end_composite_mask.side_effect = lambda transfer=(): calls.append(
            ("end-mask", transfer))
        surface.end_clip_group.side_effect = lambda: calls.append(("pop-mask",))
        self.view._d2d_surface = surface
        self.view._d2d_requested = True
        self.view._vector_pages[0] = scene
        ratio = max(1.0, self.view.viewport().devicePixelRatioF())
        self.view._d2d_size = (self.view.viewport().size(), ratio)

        self.view._paint_gpu()
        self.assertEqual(calls, [
            ("begin-mask", (0, 0, 100, 80), True, 0xff000000),
            ("fill", path, 0xffffffff),
            ("end-mask", ()),
            ("fill", path, 0xffff0000),
            ("pop-mask",),
        ])

        self.view._d2d_surface = None
        self.view._d2d_vector_paths.clear()
        self.view._d2d_requested = False

    def test_same_page_refresh_asks_document_for_invalidated_vector_scene(self):
        from pdfeditor.gpu_raster import VectorPage, VectorPath

        first = VectorPage(True, (VectorPath(
            (("move", 10, 10), ("line", 20, 20)),
            stroke_argb=0xff000000),))
        self.view._d2d_requested = True
        with patch.object(
                self.doc, "cached_gpu_vector_page",
                side_effect=(first, None)) as vector_page, \
                patch.object(self.doc, "gpu_vector_page", side_effect=AssertionError):
            self.view.render_document(self.doc, [0], 0)
            self.assertIs(self.view._vector_pages[0], first)
            self.doc.invalidate_render(0)
            self.view.render_document(self.doc, [0], 0)
        self.assertEqual(vector_page.call_count, 2)
        self.assertFalse(self.view._vector_pages[0].supported)
        self.assertEqual(self.view._vector_pages[0].reason, "GPU scene awaiting first frame")
        self.view._d2d_requested = False

    def test_uncached_gpu_preparation_waits_for_preview_paint_in_both_modes(self):
        from PyQt5.QtGui import QPaintEvent
        for mode in ("auto", "gpu"):
            with self.subTest(mode=mode):
                self.view._render_mode = mode
                self.view._d2d_requested = True
                self.view._d2d_surface = Mock()
                self.view._d2d_surface.info.driver = "hardware"
                order = []
                with patch.object(self.doc, "gpu_scene_complexity", side_effect=AssertionError), \
                        patch.object(self.doc, "gpu_vector_page", side_effect=AssertionError), \
                        patch.object(self.doc, "cached_gpu_vector_page", return_value=None), \
                        patch.object(self.view, "_ensure_gpu"), \
                        patch.object(self.view, "_paint_gpu", side_effect=lambda: order.append("paint")), \
                        patch.object(self.view, "_start_vector_refine_worker",
                                     side_effect=lambda page: order.append("worker")):
                    self.view.render_document(self.doc, [0], 0)
                    self.assertIn(0, self.view._previews)
                    self.assertEqual(self.view.render_diagnostic(0)["mode"], "pending")
                    self.view._refresh_next_vector_page()
                    self.assertEqual(order, [])
                    self.view.paintEvent(QPaintEvent(self.view.viewport().rect()))
                    self.assertEqual(order, ["paint"])
                    self.view._refresh_next_vector_page()
                    self.assertEqual(order, ["paint", "worker"])
                self.view.stop_rendering()
                self.view._d2d_surface = None
                self.view._d2d_requested = False

    def test_render_failure_keeps_preview_and_stops_queue(self):
        self.view._plan_tiles()
        errors = []
        self.view.render_failed.connect(errors.append)
        with patch.object(self.doc, "render_region", side_effect=RuntimeError("tile failure")):
            self.view._render_next_tile()
        self.assertEqual(errors, ["tile failure"])
        self.assertFalse(self.view._pending)
        self.assertIn(0, self.view._previews)

    def test_headless_raster_matches_cropped_rotated_tile(self):
        from PyQt5.QtTest import QSignalSpy

        clip = (7.3, 8.2, 120.4, 151.9)
        result = QSignalSpy(self.view._raster_worker.ready)
        request = ("test", -1, 1)
        self.assertTrue(self._submit_worker(self.doc, request, 1, 2.15, clip))
        self.assertTrue(result.wait(8000))
        token, pixels, error = result[0]
        self.assertEqual(token, request)
        self.assertIsNone(error)
        self.assertEqual(pixels, self.doc.render_region(1, 2.15, clip))

    def test_region_matches_full_render_including_cropped_rotated_page(self):
        for page in (0, 1):
            for zoom in (0.83, 2.15):
                width, height, stride, samples = self.doc.render(page, zoom)
                x, y, w, h, tile_stride, tile = self.doc.render_region(
                    page, zoom, (39.3, 40.2, 340.7, 390.1))
                expected = b"".join(samples[row * stride + x * 3:row * stride + (x + w) * 3]
                                    for row in range(y, y + h))
                self.assertEqual(tile_stride, w * 3)
                self.assertEqual(tile, expected)

    def test_region_rejects_unbounded_or_invalid_requests(self):
        for scale, rect in ((8, (0, 0, 600, 840)), (0, (0, 0, 10, 10)),
                            (float("inf"), (0, 0, 10, 10)), (1, (0, 0, 0, 0)),
                            (1, (0, float("nan"), 20, 20))):
            with self.subTest(scale=scale, rect=rect), self.assertRaises(ValueError):
                self.doc.render_region(0, scale, rect)

    def test_view_rotation_keeps_pdf_unchanged_and_reuses_previews(self):
        original = Path(self.doc.path).read_bytes()
        with patch.object(self.doc, "render", wraps=self.doc.render) as render:
            self.view.rotate_page_view(0, 90)
            render.assert_not_called()
            self.assertEqual(self.view.displayed_page_size(self.doc, 0), (840, 600))
            self.assertEqual(self.view.sceneRect().width(), 840)
            self.view.render_document(self.doc, [2], 2)
            self.view._render_next_tile()
            self.view.render_document(self.doc, [0], 0)
            self.view._render_next_tile()
        # Switching pages can make new previews; rotating alone does not.
        self.assertEqual(render.call_count, 2)
        self.assertEqual(self.view.page_rotation(0), 90)
        self.view.rotate_page_view(0, -90)
        self.assertEqual(self.view.page_rotation(0), 0)
        self.assertFalse(self.view._rotations)
        self.assertEqual(self.doc._doc[0].rotation, 0)
        self.assertFalse(self.doc._doc.is_dirty)
        self.assertEqual(Path(self.doc.path).read_bytes(), original)

    def test_all_view_rotations_align_tiles_pointer_zoom_and_overlays(self):
        from PyQt5.QtCore import QPointF, QRectF
        self.view.preview_zoom(3)
        point = QPointF(150, 200)
        for angle in (0, 90, 180, 270):
            self.view.rotate_page_view(0, angle - self.view.page_rotation(0))
            self.view.center_on_document_point(point)
            self.finish_tiles()
            cursor = self.view.mapFromScene(self.view._page_transforms[0].map(point))
            mapped = self.view.canvas._page_point(self.view.mapToScene(cursor))
            self.assertLess((mapped[1] - point).manhattanLength(), 1)
            before = self.view.viewport().grab().toImage().pixelColor(cursor)
            self.assertLess(abs(before.red() - 51), 3)
            self.assertLess(abs(before.green() - 153), 3)
            self.assertLess(abs(before.blue() - 204), 3)
            self.view.canvas.set_selection([QRectF(140, 190, 20, 20)])
            after = self.view.viewport().grab().toImage().pixelColor(cursor)
            self.assertNotEqual(before, after)
            self.view.canvas.set_selection([])
            self.view.preview_zoom(8, cursor)
            mapped_after = self.view.canvas._page_point(self.view.mapToScene(cursor))
            self.assertLess((mapped_after[1] - point).manhattanLength(), 1)
            self.view.preview_zoom(3)

    def test_rotated_two_page_selection_and_thumbnail_marker(self):
        from PyQt5.QtCore import QPointF, QRectF, Qt
        from PyQt5.QtTest import QTest
        self.view.render_document(self.doc, [0, 2], 2)
        self.view.rotate_page_view(2, 90)
        self.view.preview_zoom(0.4)
        first, second = [rect for _page, _pix, rect in self.view.canvas._pages]
        self.assertAlmostEqual(second.left(), first.right() + 16)
        self.assertEqual(second.width(), 840 * .4)
        point = QPointF(150, 200)
        cursor = self.view.mapFromScene(self.view._page_transforms[2].map(point))
        clicked = []
        self.view.canvas.ctrl_clicked.connect(clicked.append)
        QTest.mouseClick(self.view.viewport(), Qt.LeftButton, Qt.ControlModifier, cursor)
        self.assertEqual(len(clicked), 1)
        self.assertLess((clicked[0] - point).manhattanLength(), 1)
        self.view.preview_zoom(8)
        self.view.center_on_page_fraction(QPointF(.6, .7))
        marker = self.view.visible_page_rect()
        self.assertAlmostEqual(marker.center().x(), .6, delta=.001)
        self.assertAlmostEqual(marker.center().y(), .7, delta=.001)
        self.view.ensure_rect_visible(QRectF(100, 100, 10, 10))
        self.assertTrue(self.view._visible_scene_rect().contains(
            self.view._page_transforms[2].mapRect(QRectF(100, 100, 10, 10))))

    def test_view_rotation_retained_on_save_refresh_but_not_new_file(self):
        from pdfeditor.core import Document
        self.view.rotate_page_view(0, 90)
        refreshed = Document(self.doc.path, read_only=True)
        other_path = Path(self.directory.name) / "other.pdf"
        other_path.write_bytes(Path(self.doc.path).read_bytes())
        other = Document(str(other_path), read_only=True)
        try:
            self.view.render_document(refreshed, [0], 0)
            self.assertEqual(self.view.page_rotation(0), 90)
            self.view.render_document(other, [0], 0)
            self.assertEqual(self.view.page_rotation(0), 0)
        finally:
            self.view.clear()
            refreshed.close()
            other.close()

    def test_cmyk_documents_still_use_rgb_gpu_pipeline(self):
        self.view._d2d_requested = True
        self.view._d2d_hardware_requested = True
        with patch.object(self.doc, "color_space", return_value="CMYK"):
            self.view.render_document(self.doc, [0], 0)
            self.assertTrue(self.view._gpu_initial_frame_pending)
            self.assertIsNotNone(self.view._nearby_prefetch_window())

    def test_cpu_tile_rasterizer_runs_up_to_four_concurrent_workers(self):
        import threading
        import time
        from pdfeditor import dev_trace
        from pdfeditor.reader_raster import ReaderRaster, _Session

        worker = ReaderRaster(None, max_workers=4)
        self.addCleanup(worker.reset)
        dev_trace.set_capture(True)
        self.addCleanup(dev_trace.set_capture, False)
        dev_trace.drain()

        barrier = threading.Barrier(4, timeout=5.0)
        seen_slots = []
        seen_lock = threading.Lock()

        def parallel_render(session_self, page, zoom, clip):
            token = dev_trace.worker_start(
                f"CPU Worker #{session_self.slot}", f"CPU 래스터 · p.{int(page) + 1}")
            try:
                with seen_lock:
                    seen_slots.append(session_self.slot)
                barrier.wait()
                return (0, 0, 2, 2, 6, b"\x80" * 12)
            finally:
                dev_trace.worker_finish(token)

        received = []
        worker.ready.connect(lambda tok, pix, err: received.append((tok, pix, err)))
        with patch.object(_Session, "render", parallel_render):
            self.view._raster_worker = worker
            self.view._d2d_requested = False
            self.view._page_sizes = {0: (600.0, 800.0)}
            self.view._raster_previews = {}
            self.view._previews = {0: Mock()}
            self.view._pending = [(0, 1.0, c, 0) for c in range(4)]
            with patch.object(self.view, "isVisible", return_value=True):
                self.view._render_next_tile()
            self.assertTrue(worker.busy)
            self.assertFalse(self.view._pending)
            deadline = time.monotonic() + 5.0
            while len(received) < 4 and time.monotonic() < deadline:
                self.app.processEvents()
                time.sleep(0.01)
            self.assertEqual(len(received), 4)
            self.assertFalse(worker.busy)
            self.assertEqual(set(seen_slots), {0, 1, 2, 3})
            events = dev_trace.drain()
            self.assertEqual({ev[4] for ev in events}, {
                "CPU Worker #0", "CPU Worker #1", "CPU Worker #2", "CPU Worker #3"})


if __name__ == "__main__":
    unittest.main()
