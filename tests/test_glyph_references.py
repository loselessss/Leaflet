"""Batch-local glyph references must produce the exact original scene."""
import struct
import unittest

from pdfeditor._path_packer import compile_native_scene


def glyph(x, path=None, index=0):
    payload = struct.pack("<6dII4dQ", 12, 0, 0, 12, x, 40, 0,
                          2 if path is None else 1, x / 100, 0, 0, 1,
                          index if path is None else len(path))
    payload += path or b""
    return struct.pack("<IQ", 0, len(payload)) + payload


class GlyphReferenceTests(unittest.TestCase):
    def test_repeated_shapes_keep_transforms_colors_and_empty_spaces(self):
        path = struct.pack("<BddBddBddB", 1, 0, 0, 2, 1, 0, 2, 1, 1, 4)
        second = path.replace(struct.pack("<d", 1), struct.pack("<d", 2))
        prefix = glyph(10, b"") + glyph(20, path) + glyph(30, second)
        original = prefix + glyph(40, second) + glyph(50, path)
        compact = prefix + glyph(40, index=1) + glyph(50)
        for workers in (1, 4):
            self.assertEqual(compile_native_scene(original, workers).to_bytes(),
                             compile_native_scene(compact, workers).to_bytes())

    def test_missing_reference_is_rejected(self):
        with self.assertRaisesRegex(ValueError, "unknown glyph reference"):
            compile_native_scene(glyph(10))
