"""Locate HWPX memo anchors on the PDF pages actually displayed by Leaflet."""

from dataclasses import dataclass
from os.path import commonprefix
from unicodedata import normalize

import pymupdf


def _compact(text):
    return "".join(normalize("NFKC", text).split())


@dataclass(frozen=True)
class MemoLocation:
    page: int
    rects: tuple


class MemoLocator:
    def __init__(self, hints):
        self._queries = {}
        self._best = {}
        for key, (quote, before, after) in hints.items():
            needle, before, after = map(_compact, (quote, before, after))
            if needle or before or after:
                self._queries[key] = needle, before, after

    def __bool__(self):
        return bool(self._queries)

    def add_page(self, index, page):
        raw = page.get_text("rawdict", flags=pymupdf.TEXTFLAGS_RAWDICT & ~pymupdf.TEXT_PRESERVE_IMAGES)
        parts, glyphs = [], []
        for block_index, block in enumerate(raw["blocks"]):
            for line_index, line in enumerate(block.get("lines", ())):
                line_key = block_index, line_index
                for span in line["spans"]:
                    for char in span["chars"]:
                        text = _compact(char["c"])
                        if text:
                            parts.append(text)
                            glyphs.extend([(line_key, char["bbox"])] * len(text))
        text = "".join(parts)
        for key, (needle, before, after) in self._queries.items():
            if needle:
                for start in _occurrences(text, needle):
                    end = start + len(needle)
                    left = text[max(0, start - len(before)):start]
                    right = text[end:end + len(after)]
                    score = len(commonprefix((before[::-1], left[::-1]))) + len(commonprefix((after, right)))
                    if score or len(needle) > 3 or not (before or after):
                        self._record(key, score, index, glyphs, start, end)
            else:
                # A zero-length memo marks the boundary between adjacent text.
                context = before + after
                for match in _occurrences(text, context):
                    point = match + len(before) - (0 if after else 1)
                    self._record(key, len(context), index, glyphs, point, point + 1)

    def _record(self, key, score, page, glyphs, start, end):
        best, _location = self._best.get(key, (-1, None))
        if score > best:
            self._best[key] = score, MemoLocation(page, _line_rects(glyphs[start:end]))
        elif score == best:
            self._best[key] = score, None

    def locations(self):
        return {key: location for key, (_score, location) in self._best.items() if location is not None}


def _occurrences(text, needle):
    start = text.find(needle)
    while start != -1:
        yield start
        start = text.find(needle, start + 1)


def _line_rects(glyphs):
    rects, last = [], None
    for line, rect in glyphs:
        if line == last:
            x0, y0, x1, y1 = rects[-1]
            rects[-1] = min(x0, rect[0]), min(y0, rect[1]), max(x1, rect[2]), max(y1, rect[3])
        else:
            rects.append(rect)
            last = line
    return tuple(rects)
