import unittest
from types import SimpleNamespace
from unittest.mock import Mock, patch

from pdfeditor.viewer import ViewerMixin


class ThumbnailSchedulingTests(unittest.TestCase):
    def test_one_thumbnail_per_tick_and_queue_finishes(self):
        rendered = set()
        thumbs = Mock()
        thumbs.thumbnail_width.return_value = 100
        thumbs.visible_rows.return_value = [0, 1, 2]
        thumbs.is_rendered.side_effect = lambda row, width, **kwargs: row in rendered
        thumbs.set_thumb.side_effect = lambda row, image, **kw: rendered.add(row)
        worker = Mock(request=None)
        worker.submit.side_effect = lambda _doc, token, *_args: setattr(worker, "request", token)
        host = SimpleNamespace(
            doc=Mock(page_count=3), thumbs=thumbs, view=SimpleNamespace(),
            _view_ready=True, _thumb_worker=worker, _thumb_failed=set(), is_editor_overview=lambda: False,
            _displayed_page_size=lambda row: (500, 700),
            _schedule_thumbs=Mock(), update_thumbnail_viewport_marker=Mock())
        host._display_thumbnail = lambda row, *_args, **_kwargs: thumbs.set_thumb(row, None)
        with patch("pdfeditor.viewer.render_pixel_ratio", return_value=1):
            for count in range(1, 4):
                ViewerMixin._render_visible_thumbs(host)
                self.assertEqual(len(rendered), count - 1)
                token, worker.request = worker.request, None
                ViewerMixin._finish_thumbnail_job(host, token, (0, 0, 1, 1, 3, b"\xff\xff\xff"), None)
                self.assertEqual(len(rendered), count)
            ViewerMixin._render_visible_thumbs(host)
        host.doc.render.assert_not_called()
        self.assertEqual(host._schedule_thumbs.call_count, 3)

    def test_initial_layout_takes_priority(self):
        host = SimpleNamespace(doc=object(), thumbs=Mock(), _thumb_worker=Mock(request=None), _view_ready=False,
                               is_editor_overview=lambda: False,
                               _schedule_thumbs=Mock())
        ViewerMixin._render_visible_thumbs(host)
        host._schedule_thumbs.assert_called_once()

    def test_search_renders_selected_result_at_a_bounded_resolution(self):
        thumbs = Mock()
        thumbs.thumbnail_width.return_value = 300
        thumbs.visible_rows.return_value = [0, 2]
        thumbs.currentRow.return_value = 2
        thumbs.is_rendered.return_value = False
        worker = Mock(request=None)
        host = SimpleNamespace(
            doc=Mock(page_count=4), thumbs=thumbs, view=SimpleNamespace(),
            _sidebar_mode="search", _view_ready=True, _thumb_worker=worker, _thumb_failed=set(),
            _displayed_page_size=lambda _page: (500, 1000),
            update_thumbnail_viewport_marker=Mock())
        ViewerMixin._render_visible_thumbs(host)
        document, _token, page, zoom, clip = worker.submit.call_args.args
        self.assertIs(document, host.doc)
        self.assertEqual(page, 2)
        self.assertEqual((zoom * 500, zoom * 1000), (96, 192))
        self.assertIsNone(clip)
        thumbs.is_rendered.assert_called_once_with(2, 300, allow_rough=True)
