"""Locate HWPX memo anchors on the PDF pages actually displayed by Leaflet."""

from collections import defaultdict
from dataclasses import dataclass
import json
from os.path import commonprefix
import re
from unicodedata import normalize

import pymupdf


def _compact(text):
    return "".join(normalize("NFKC", text).split())


@dataclass(frozen=True)
class MemoLocation:
    page: int
    rects: tuple


_LAYOUT_PAGE = re.compile(rb"^=== (\d+)\S+ .*? ([\d.]+)x([\d.]+)px\)")
_LAYOUT_NODE = re.compile(
    rb"^( +)(\S+) +y= *(-?[\d.]+)\.\. *(-?[\d.]+) h= *[\d.]+ "
    rb"x= *(-?[\d.]+) w= *([\d.]+) *(.*)$"
)
_LAYOUT_PARAGRAPH = re.compile(rb"\bpi=(\d+)\b")
_LAYOUT_CELL = re.compile(rb"\br=(\d+) c=(\d+)\b")
_LAYOUT_OUTPUT_LIMIT = 32 * 1024 * 1024


def layout_sections(path, count, section_count):
    if path.stat().st_size > _LAYOUT_OUTPUT_LIMIT:
        return ()
    report = json.loads(path.read_bytes())
    pages = report["pages"]
    if report["pageCount"] != count or len(pages) != count:
        return ()
    sections = tuple(page["section"] for page in pages)
    if any(type(section) is not int or not 0 <= section < section_count for section in sections):
        return ()
    return sections


def layout_memo_locations(path, sections, page_sizes, addresses, text_locations):
    """Read the pinned rhwp layout tree for positions without unique PDF text."""
    if path.stat().st_size > _LAYOUT_OUTPUT_LIMIT:
        return {}
    wanted = set(addresses.values())
    regions = defaultdict(lambda: defaultdict(set))
    headings = 0
    with path.open("rb") as stream:
        for line in stream:
            header = _LAYOUT_PAGE.match(line)
            if header is not None:
                page = int(header[1]) - 1
                if page != headings or page >= len(page_sizes):
                    return {}
                headings += 1
                section = sections[page]
                width, height = page_sizes[page]
                tree_width, tree_height = float(header[2]), float(header[3])
                if min(tree_width, tree_height) <= 0:
                    return {}
                sx, sy = width / tree_width, height / tree_height
                if abs(sx - sy) > 0.01:
                    return {}
                parents = []
                continue
            node = _LAYOUT_NODE.match(line) if headings else None
            if node is None:
                continue
            indent, kind, y0, y1, x0, w, details = node.groups()
            depth = len(indent)
            while parents and parents[-1][0] >= depth:
                parents.pop()
            parent = parents[-1] if parents else (0, None, None)
            address = None
            paragraph = None
            if parent[1] == b"Column" and kind in (b"TextLine", b"Table"):
                index = _LAYOUT_PARAGRAPH.search(details)
                if index is not None:
                    paragraph = int(index[1])
                    if kind == b"TextLine":
                        address = (section, paragraph)
            elif parent[1] == b"Table" and parent[2] is not None and kind == b"TableCell":
                cell = _LAYOUT_CELL.search(details)
                if cell is not None:
                    address = (section, parent[2], int(cell[1]), int(cell[2]))
            parents.append((depth, kind, paragraph))
            if address in wanted:
                x, y = float(x0), float(y0)
                rect = (max(0., x * sx), max(0., y * sy),
                        min(width, (x + float(w)) * sx), min(height, float(y1) * sy))
                if rect[0] < rect[2] and rect[1] < rect[3]:
                    regions[address][page].add(rect)
    if headings != len(page_sizes):
        return {}
    located = {}
    for key, address in addresses.items():
        choices = regions.get(address, {})
        text = text_locations.get(key)
        if text is not None and text.page in choices:
            x0, y0, x1, y1 = text.rects[0]
            x, y = (x0 + x1) / 2, (y0 + y1) / 2
            if any(left - 2 <= x <= right + 2 and top - 2 <= y <= bottom + 2
                   for left, top, right, bottom in choices[text.page]):
                located[key] = text
                continue
        if len(choices) == 1:
            page, rects = next(iter(choices.items()))
            located[key] = MemoLocation(page, tuple(sorted(rects, key=lambda rect: (rect[1], rect[0]))))
    return located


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
