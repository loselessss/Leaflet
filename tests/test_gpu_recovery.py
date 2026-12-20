import json
import os
from pathlib import Path
import tempfile
from types import SimpleNamespace
from unittest import TestCase
from unittest.mock import Mock, patch

from pdfeditor.gpu_recovery import GpuSession, _meta_path
from pdfeditor.reader_widget import ReaderPageView


class GPURecoveryTests(TestCase):
    def setUp(self):
        self.doc = SimpleNamespace()
        self.view = Mock(_document=self.doc, _d2d_requested=True)
        timer = patch("pdfeditor.reader_widget.QTimer")
        self.timer = timer.start()
        self.addCleanup(timer.stop)

    def test_recent_worker_failures_only(self):
        with patch("pdfeditor.reader_widget.time.monotonic", side_effect=[0, 29, 30, 31]):
            for _ in range(3):
                ReaderPageView._gpu_job_failed(self.view, "GPU scene worker exited")
            self.timer.singleShot.assert_not_called()
            ReaderPageView._gpu_job_failed(self.view, "GPU scene worker exited")
        self.timer.singleShot.assert_called_once_with(0, self.view._recover_gpu_document)
        ReaderPageView._recover_gpu_document(self.view)
        self.view._release_d2d_surface.assert_called_once_with(disable=True)

    def test_device_loss_queued_before_document_switch(self):
        ReaderPageView._gpu_job_failed(self.view, "HRESULT 0x887A0005")
        self.timer.singleShot.assert_called_once_with(0, self.view._recover_gpu_document)
        self.view._document = SimpleNamespace()
        ReaderPageView._recover_gpu_document(self.view)
        self.view._release_d2d_surface.assert_not_called()
        self.assertIn("0x887A0005", self.doc._gpu_cpu_reason)

    def test_cpu_does_not_retry_gpu(self):
        self.view._d2d_requested = False
        ReaderPageView._gpu_job_failed(self.view, "0x8007000e")
        self.timer.singleShot.assert_not_called()
        self.view._schedule_refine.assert_not_called()

    def test_failed_paint_rebuilds_viewport_outside_paint(self):
        self.view._render_mode = "gpu"
        self.view._backend_failure = "device lost"
        with patch("pdfeditor.reader_widget._rust.reader_release_d2d"):
            ReaderPageView._release_d2d_surface(self.view, disable=True)
        self.timer.singleShot.assert_called_once_with(0, self.view._install_cpu_viewport)
        self.view._d2d_requested = False
        with patch("pdfeditor.reader_widget._rust.reader_set_render_backend") as switch:
            ReaderPageView._install_cpu_viewport(self.view)
            self.assertEqual(switch.call_args.args[:2], (self.view, "cpu"))
            self.assertEqual(self.view._gpu_restore, "gpu")
            self.assertEqual(self.doc._gpu_cpu_reason, "device lost")
            self.view.viewport.return_value.update.assert_called_once()
            self.view._document = SimpleNamespace()
            ReaderPageView._install_cpu_viewport(self.view)
            switch.assert_called_once()


class GpuSessionRecoveryTests(TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.addCleanup(self.folder.cleanup)
        self.dir = Path(self.folder.name)
        self.identity = {
            "version": "1.41.5",
            "executable": "c:\\program files\\leaflet\\leaflet.exe",
            "size": 1000,
            "mtime_ns": 123456,
        }

    def _write_stale_lock(self, name="gpu-dead.lock", meta=None):
        lock_path = self.dir / name
        lock_path.write_text("999999\n", encoding="utf-8")
        if meta is not None:
            _meta_path(lock_path).write_text(json.dumps(meta), encoding="utf-8")
        return lock_path

    def test_prompts_only_on_matching_binary_without_update_handoff(self):
        lock_path = self._write_stale_lock(meta=self.identity)
        session = GpuSession(self.dir, identity=self.identity)
        with patch("pdfeditor.gpu_recovery.settings.render_backend", return_value="auto"), \
                patch("pdfeditor.gpu_recovery.ask_cpu", return_value=True) as ask, \
                patch.dict(os.environ, {}, clear=False):
            session.recover()
            ask.assert_called_once()
            self.assertEqual(os.environ.get("LEAFLET_RENDER_BACKEND"), "cpu")
        self.assertFalse(lock_path.exists())
        self.assertFalse(_meta_path(lock_path).exists())

    def test_ignores_stale_lock_from_upgraded_or_missing_meta_build(self):
        old_identity = dict(self.identity, version="1.41.4", mtime_ns=111111)
        upgraded = self._write_stale_lock("gpu-upgraded.lock", meta=old_identity)
        legacy = self._write_stale_lock("gpu-legacy.lock", meta=None)
        session = GpuSession(self.dir, identity=self.identity)
        with patch("pdfeditor.gpu_recovery.settings.render_backend", return_value="auto"), \
                patch("pdfeditor.gpu_recovery.ask_cpu") as ask:
            session.recover()
            ask.assert_not_called()
        self.assertFalse(upgraded.exists())
        self.assertFalse(_meta_path(upgraded).exists())
        self.assertFalse(legacy.exists())

    def test_ignores_stale_lock_when_update_handoff_is_ready(self):
        ready = self.dir / "update-sessions" / "tmp123" / "ready"
        ready.parent.mkdir(parents=True)
        ready.write_bytes(b"pending")
        lock_path = self._write_stale_lock(meta=self.identity)
        session = GpuSession(self.dir, identity=self.identity)
        with patch("pdfeditor.gpu_recovery.settings.render_backend", return_value="auto"), \
                patch("pdfeditor.gpu_recovery.ask_cpu") as ask:
            session.recover()
            ask.assert_not_called()
        self.assertFalse(lock_path.exists())

    def test_unwatch_and_commit_data_release_lock_and_meta(self):
        class FakeSignal:
            def connect(self, _slot):
                pass

        view = SimpleNamespace(
            render_device="gpu",
            _d2d_hardware_requested=True,
            render_device_changed=FakeSignal(),
            destroyed=FakeSignal(),
        )
        session = GpuSession(self.dir, identity=self.identity)
        session.watch(view)
        self.assertTrue(session.lock_path.is_file())
        self.assertTrue(session.meta_path.is_file())

        session.unwatch(view)
        self.assertFalse(session.lock_path.exists())
        self.assertFalse(session.meta_path.exists())

        session.watch(view)
        self.assertTrue(session.lock_path.is_file())
        session.on_commit_data()
        self.assertFalse(session.lock_path.exists())
        self.assertFalse(session.meta_path.exists())
