"""Background result ownership, GUI responsiveness, cancellation and staleness."""
from pathlib import Path
import pickle
import tempfile
import threading
import time
import unittest
from unittest.mock import Mock, patch, PropertyMock

from pdfeditor import scene_worker_result as results
from pdfeditor.gpu_raster import VectorPage


def wait_ready(reader):
    deadline = time.monotonic() + 5
    while not reader.done() and time.monotonic() < deadline:
        time.sleep(.001)
    if not reader.done():
        raise AssertionError('background result did not finish')


class SceneResultReadTests(unittest.TestCase):
    def test_cancelled_queued_read_skips_decode_and_releases_files(self):
        with tempfile.TemporaryDirectory() as directory:
            directories = [Path(directory)/str(i) for i in range(2)]
            for path in directories:
                path.mkdir()
                (path/'result').write_bytes(b'private input')
            entered, release = threading.Event(), threading.Event()
            def blocked(_stream):
                entered.set()
                if not release.wait(5):
                    raise RuntimeError('test release timed out')
                return VectorPage(True)
            with patch.object(results, 'load', side_effect=blocked) as decode:
                first = results.SceneResultRead(str(directories[0]/'result'), str(directories[0]))
                try:
                    self.assertTrue(entered.wait(2))
                    second = results.SceneResultRead(str(directories[1]/'result'), str(directories[1]))
                    second.cancel()
                    self.assertFalse(second.done())
                finally:
                    release.set()
                    wait_ready(first)
                wait_ready(second)
                self.assertEqual(decode.call_count, 1)
                self.assertEqual(second.take(), (None, None))
                self.assertFalse(any(path.exists() for path in directories))
                self.assertEqual(first.take(), (VectorPage(True), None))
                self.assertEqual(first.take(), (None, None))
