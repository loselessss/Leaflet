"""Read HWPX memos and update plain text runs in the original package."""

from bisect import bisect_left
from collections import Counter
from copy import copy
from dataclasses import dataclass, replace
from datetime import datetime
import os
from pathlib import Path
import re
import shutil
import struct
import sys
import tempfile
import time
from uuid import uuid4
from xml.parsers import expat
from xml.sax.saxutils import escape
from zipfile import BadZipFile, ZipFile

from .filetypes import is_hwpx

_OLE2_MAGIC = b"\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1"


_PARAGRAPH = "http://www.hancom.co.kr/hwpml/2011/paragraph "
_SECTION_ROOT = "http://www.hancom.co.kr/hwpml/2011/section sec"
_SECTION = re.compile(r"Contents/section([0-9]+)\.xml")
_TAG = re.compile(rb"""<(?:[^>"']|"[^"]*"|'[^']*')*>""")
_LINE_TEXT_POSITION = re.compile(rb'''(\stextpos\s*=\s*["'])([0-9]+)''')
_SECTION_LIMIT = 32 * 1024**2
_PACKAGE_LIMIT = 512 * 1024**2
HWPX_ERRORS = (BadZipFile, expat.ExpatError, OSError, ValueError, RuntimeError)


def renderer_path():
    base = Path(getattr(sys, "_MEIPASS", Path(__file__).resolve().parents[1]))
    bundled = base / "native" / "rhwp.exe"
    if not getattr(sys, "frozen", False):
        bundled = bundled.parent / "bin" / bundled.name
    return str(bundled) if bundled.is_file() else None


@dataclass(frozen=True)
class TextRun:
    section: str
    paragraph: int
    cell: bool
    text: str
    start: int
    end: int
    empty_tag: bytes | None = None
    opening: bytes = b""
    memo_ids: tuple = ()
    closing_end: int = 0
    layout_offset: int = 0

    def replacement(self, value):
        if any(ord(char) < 32 or 0xD800 <= ord(char) <= 0xDFFF
               or ord(char) in (0xFFFE, 0xFFFF) for char in value):
            raise ValueError("텍스트는 줄바꿈이나 제어 문자 없이 입력하세요.")
        contents = escape(value).encode("utf-8")
        if self.empty_tag is None:
            return contents
        name = self.empty_tag[1:].split(None, 1)[0].rstrip(b"/>")
        return self.empty_tag[:-2] + b">" + contents + b"</" + name + b">"


@dataclass(frozen=True)
class HwpxMemo:
    text: str
    author: str
    section: str = ""
    body_span: tuple = ()
    body_tags: tuple = ()
    number: int = 0
    field_id: str | None = None
    location_hint: tuple = ()
    layout_address: tuple = ()

    @property
    def editable(self):
        return bool(self.body_span)

    def replacement(self, text):
        sublist, paragraph, run = self.body_tags
        prefix = _name(sublist).removesuffix(b"subList")
        return _element(sublist, _memo_body(prefix, text, paragraph, run))


@dataclass(frozen=True)
class NewHwpxMemo:
    row: int
    start: int
    end: int
    anchor: str
    text: str
    author: str
    field_id: int
    number: int
    created: str
    filetime: int

    def offsets(self, text):
        if text == self.anchor or (self.start == 0 and self.end == len(self.anchor)):
            return (self.start, self.end) if text == self.anchor else (0, len(text))
        selected = self.anchor[self.start:self.end]
        start = text.find(selected)
        if start < 0 or text.find(selected, start + 1) >= 0:
            raise ValueError("수정한 본문에서 메모의 위치를 찾을 수 없습니다. 메모를 단 글자를 확인해 주세요.")
        return start, start + len(selected)

    def markers(self, prefix):
        number, field = str(self.number), str(self.field_id)
        low, high = self.filetime & 0xffffffff, self.filetime >> 32
        command = f"MEMO/65535/{number}/{low}/{high}/{self.author}/\\;;"
        parameters = (
            ("integerParam", "Prop", "0"), ("stringParam", "Command", command),
            ("stringParam", "ID", f"memo{number}"), ("integerParam", "Number", number),
            ("stringParam", "Author", self.author), ("stringParam", "MemoShapeIDRef", "65535"),
            ("stringParam", "CreateDateTime", self.created),
        )
        ns = prefix.decode("utf-8")
        elements = "".join(f'<{ns}{tag} name="{name}">{escape(value)}</{ns}{tag}>'
                           for tag, name, value in parameters)
        declaration = f'xmlns{":" + ns[:-1] if ns else ""}="{_PARAGRAPH.strip()}"'
        begin = (f'<{ns}ctrl {declaration}><{ns}fieldBegin id="{field}" type="MEMO" name="" '
                 f'editable="1" dirty="0" zorder="-1" fieldid="{field}" metaTag="">'
                 f'<{ns}parameters cnt="7" name="">{elements}</{ns}parameters>').encode()
        sublist = (f'<{ns}subList id="" textDirection="HORIZONTAL" lineWrap="BREAK" vertAlign="TOP" '
                   'linkListIDRef="0" linkListNextIDRef="0" textWidth="0" textHeight="0" '
                   'hasTextRef="0" hasNumRef="0">').encode()
        begin += _element(sublist, _memo_body(prefix, self.text))
        end = f'<{ns}ctrl {declaration}><{ns}fieldEnd beginIDRef="{field}" fieldid="{field}"/></{ns}ctrl>'
        return begin + f'</{ns}fieldBegin></{ns}ctrl>'.encode(), end.encode()


def normalize_memo(text):
    text = text.replace("\r\n", "\n").replace("\r", "\n")
    if any((ord(char) < 32 and char not in "\n\t") or 0xd800 <= ord(char) <= 0xdfff
           or char in "\ufffe\uffff" for char in text):
        raise ValueError("메모에 저장할 수 없는 문자가 있습니다.")
    return text


def _name(opening):
    return opening[1:-1].split(None, 1)[0].rstrip(b"/")


def _element(opening, content):
    if opening.endswith(b"/>"):
        opening = opening[:-2] + b">"
    return opening + content + b"</" + _name(opening) + b">"


def _memo_body(prefix, text, paragraph=b"", run=b""):
    paragraph = paragraph or b"<" + prefix + (
        b'p id="0" paraPrIDRef="0" styleIDRef="0" pageBreak="0" columnBreak="0" merged="0">')
    run = run or b"<" + prefix + b'run charPrIDRef="0">'
    contents = escape(normalize_memo(text)).encode().replace(b"\n", b"<" + prefix + b"lineBreak/>")
    contents = contents.replace(b"\t", b"<" + prefix + b"tab/>")
    return _element(paragraph, _element(run, _element(b"<" + prefix + b"t>", contents)))


def _utf16_units(text):
    return len(text.encode("utf-16-le")) // 2


@dataclass(frozen=True)
class _LineCacheUpdate:
    offsets: tuple | None

    def apply(self, cache):
        if self.offsets is None:
            # One line at offset zero needs no address translation, even with inline objects.
            positions = list(_LINE_TEXT_POSITION.finditer(cache))
            return cache if len(positions) == 1 and int(positions[0][2]) == 0 else b""

        def shift(match):
            position = int(match[2])
            # Each inserted begin/end control occupies eight UTF-16 slots.
            shifted = position + 8 * bisect_left(self.offsets, position)
            return match[1] + str(shifted).encode()

        return _LINE_TEXT_POSITION.sub(shift, cache)


class _MemoCapture:
    def __init__(self, depth, attributes):
        self.depth = depth
        self.field_type = attributes.get("type", "")
        self.id = attributes.get("id")
        self.text = []
        self.params = {}
        self.parameter = None
        self.body = ()
        self.paragraph = b""
        self.run = b""
        self.paragraph_style = None
        self.run_style = None
        self.plain = True

    def start(self, path, attributes, data, position):
        if path in (["parameters", "stringParam"], ["parameters", "integerParam"]):
            self.parameter = self.params.setdefault(attributes.get("name"), [])
        elif path == ["subList"]:
            self.body = position, _TAG.match(data, position).group()
        elif path == ["subList", "p"]:
            style = tuple(attributes.get(key, "0") for key in (
                "paraPrIDRef", "styleIDRef", "pageBreak", "columnBreak", "merged"))
            if self.paragraph:
                self.plain &= style == self.paragraph_style
            else:
                self.paragraph_style = style
                self.paragraph = _TAG.match(data, position).group()
        elif path == ["subList", "p", "run"]:
            style = attributes.get("charPrIDRef", "0")
            if self.run:
                self.plain &= style == self.run_style
            else:
                self.run_style = style
                self.run = _TAG.match(data, position).group()
        elif path[:1] == ["subList"]:
            name = path[-1]
            if name in ("lineBreak", "tab") and path[-2] == "t":
                self.text.append("\n" if name == "lineBreak" else "\t")
            elif name not in ("t", "linesegarray", "lineseg"):
                self.plain = False

    def end(self, path, data, position):
        if path in (["parameters", "stringParam"], ["parameters", "integerParam"]):
            self.parameter = None
        elif path[-1] == "p" and path[0] == "subList":
            self.text.append("\n")
        elif path == ["subList"]:
            start, opening = self.body
            end = start + len(opening) if opening.endswith(b"/>") else _TAG.match(data, position).end()
            self.body = start, end, opening

    def characters(self, path, text):
        if self.parameter is not None:
            self.parameter.append(text)
        elif path and path[0] == "subList" and path[-1] == "t":
            self.text.append(text)

    def finish(self, section):
        command = "".join(self.params.get("Command", ())).strip()
        if self.field_type != "MEMO" and not command.startswith("MEMO/"):
            return None
        tokens = command.split("/", 6) if command.startswith("MEMO/") else []
        author = "".join(self.params.get("Author", ())).strip()
        author = author or (tokens[5] if len(tokens) >= 6 else "")
        number = "".join(self.params.get("Number", ())).strip()
        number = number or (tokens[2] if len(tokens) >= 3 else "")
        span, tags = (), ()
        if self.plain and self.body:
            start, end, opening = self.body
            span, tags = (start, end), (opening, self.paragraph, self.run)
        number = int(number) if number.isascii() and number.isdigit() and len(number) <= 10 else 0
        return HwpxMemo("".join(self.text).removesuffix("\n"), author, section, span, tags,
                        number, self.id)


class _MemoAnchorCapture:
    """Collect text between paired field markers and its paragraph context."""

    def __init__(self):
        self.paragraphs = []
        self.active = {}
        self.hints = {}

    def start_paragraph(self):
        self.paragraphs.append(([], []))

    def end_paragraph(self):
        parts, ended = self.paragraphs.pop()
        if ended:
            text = "".join(parts)
            for field_id, quote, before, end in ended:
                self.hints[field_id] = quote, before, text[end:end + 160]

    def text(self, text):
        if self.paragraphs:
            self.paragraphs[-1][0].append(text)
            for _before, parts in self.active.values():
                parts.append(text)

    def begin(self, field_id):
        if self.paragraphs:
            before = "".join(self.paragraphs[-1][0])[-160:]
            self.active[field_id] = (before, [])

    def end(self, field_id):
        if self.paragraphs and field_id in self.active:
            before, parts = self.active.pop(field_id)
            paragraph, ended = self.paragraphs[-1]
            ended.append((field_id, "".join(parts), before, sum(map(len, paragraph))))


def _read_section(section, data):
    # Byte offsets preserve namespace prefixes, formatting, and every XML node
    # outside the edited text. HWPX section XML is normally UTF-8.
    data.decode("utf-8")
    parser = expat.ParserCreate("UTF-8", namespace_separator=" ")
    parser.StartDoctypeDeclHandler = lambda *_: _reject_doctype()
    stack = []
    fields = []
    memos = []
    paragraph = 0
    paragraphs = []
    paragraph_units = []
    complex_layouts = set()
    line_caches = {}
    cache_start = None
    active_memos = set()
    paired_memos = set()
    anchors = _MemoAnchorCapture()
    top_paragraph = -1
    table_counts = Counter()
    cell_address = []
    memo_addresses = []
    field_ids = set()
    pending = None
    parts = []
    memo = None

    def start(tag, attributes):
        nonlocal paragraph, pending, memo, cache_start, top_paragraph, cell_address
        if not stack and tag != _SECTION_ROOT:
            raise ValueError("지원하지 않는 HWPX 본문입니다.")
        name = "sec" if tag == _SECTION_ROOT else tag.removeprefix(_PARAGRAPH)
        if memo is None:
            if name == "p" and stack == ["sec"]:
                top_paragraph += 1
            elif name == "tbl" and stack == ["sec", "p", "run"]:
                table_counts[top_paragraph] += 1
            elif name == "tc" and stack == ["sec", "p", "run", "tbl", "tr"]:
                cell_address = []
            elif name == "cellAddr" and stack == ["sec", "p", "run", "tbl", "tr", "tc"]:
                row, col = attributes.get("rowAddr", ""), attributes.get("colAddr", "")
                if all(value.isascii() and value.isdigit() and len(value) <= 6
                       for value in (row, col)):
                    cell_address[:] = [int(row), int(col)]
        if name == "p":
            paragraph += 1
            paragraphs.append(paragraph)
            paragraph_units.append(0)
            anchors.start_paragraph()
        if pending is not None:
            # Tabs, line breaks, field boundaries and inline objects stay intact.
            pending = None
        body = len(stack) == 3
        table_cell = stack[-4:-2] == ["tc", "subList"]
        if (name == "t" and stack[-2:] == ["p", "run"] and (body or table_cell)
                and memo is None):
            position = parser.CurrentByteIndex
            opening = _TAG.match(data, position)
            if opening is None:
                raise ValueError("HWPX 텍스트 위치를 확인할 수 없습니다.")
            empty = opening.group() if opening.group().endswith(b"/>") else None
            pending = (position if empty else opening.end(), empty, opening.group(), paragraph_units[-1])
            parts.clear()
        if memo is None and paragraphs:
            if stack[-3:] == ["p", "run", "ctrl"]:
                if name in ("fieldBegin", "fieldEnd"):
                    paragraph_units[-1] += 8
                elif name != "colPr" or paragraph_units[-1] or paragraphs[-1] != 1:
                    complex_layouts.add(paragraphs[-1])
            elif ((stack[-2:] == ["p", "run"] and name not in ("t", "ctrl", "secPr"))
                  or stack[-3:] == ["p", "run", "t"]):
                complex_layouts.add(paragraphs[-1])
        if name == "linesegarray" and stack[-1:] == ["p"] and memo is None:
            start_pos = parser.CurrentByteIndex
            opening = _TAG.match(data, start_pos)
            cache_start = start_pos, opening.end() if opening.group().endswith(b"/>") else None
        stack.append(name)
        if memo is not None:
            memo.start(stack[memo.depth:], attributes, data, parser.CurrentByteIndex)
        elif name in ("lineBreak", "tab") and stack[-2:-1] == ["t"]:
            anchors.text(" ")
        elif name == "fieldBegin":
            field_ids.update((attributes.get("id"), attributes.get("fieldid")))
            if attributes.get("type", "") in ("MEMO", "", "CROSSREF"):
                memo = _MemoCapture(len(stack), attributes)
        elif name == "fieldEnd":
            field_id = attributes.get("beginIDRef")
            field_ids.update((field_id, attributes.get("fieldid")))
            if field_id in active_memos:
                active_memos.remove(field_id)
                paired_memos.add(field_id)
                anchors.end(field_id)

    def end(tag):
        nonlocal pending, memo, cache_start
        if memo is not None:
            if len(stack) == memo.depth:
                result = memo.finish(section)
                if result is not None:
                    memos.append(result)
                    path = stack[:-1]
                    address = None
                    if path == ["sec", "p", "run", "ctrl"]:
                        address = (top_paragraph, None)
                    elif path == ["sec", "p", "run", "tbl", "tr", "tc", "subList", "p", "run", "ctrl"]:
                        address = (top_paragraph, cell_address)
                    memo_addresses.append(address)
                    if memo.id:
                        active_memos.add(memo.id)
                        anchors.begin(memo.id)
                memo = None
            else:
                memo.end(stack[memo.depth:], data, parser.CurrentByteIndex)
        if tag == _PARAGRAPH + "t" and pending is not None:
            position, empty, opening, layout_offset = pending
            end_position = position + len(empty) if empty else parser.CurrentByteIndex
            text = "".join(parts)
            if not any(ord(char) < 32 for char in text):
                closing_end = end_position if empty else _TAG.match(data, end_position).end()
                fields.append(TextRun(section, paragraphs[-1], "tc" in stack, text, position,
                                      end_position, empty, opening, tuple(active_memos), closing_end,
                                      layout_offset))
            pending = None
        elif tag == _PARAGRAPH + "linesegarray" and cache_start and stack[-2] == "p":
            start_pos, end_pos = cache_start
            line_caches[paragraphs[-1]] = (
                start_pos, end_pos or _TAG.match(data, parser.CurrentByteIndex).end())
            cache_start = None
        if stack[-1] == "p":
            anchors.end_paragraph()
            paragraphs.pop()
            paragraph_units.pop()
        stack.pop()

    def characters(text):
        if pending is not None:
            parts.append(text)
        if memo is not None:
            memo.characters(stack[memo.depth:], text)
        elif stack and stack[-1] == "t":
            anchors.text(text)
            if paragraph_units:
                paragraph_units[-1] += _utf16_units(text)

    parser.StartElementHandler = start
    parser.EndElementHandler = end
    parser.CharacterDataHandler = characters
    def keep_markup(*_args):
        nonlocal pending
        pending = None
        if memo is not None and len(stack) > memo.depth and stack[memo.depth] == "subList":
            memo.plain = False
    parser.CommentHandler = keep_markup
    parser.ProcessingInstructionHandler = keep_markup
    parser.Parse(data, True)
    fields = [replace(field, memo_ids=tuple(id_ for id_ in field.memo_ids if id_ in paired_memos))
              if field.memo_ids else field for field in fields]
    for index, (memo, address) in enumerate(zip(memos, memo_addresses, strict=True)):
        layout = ()
        if address is not None:
            paragraph_index, cell = address
            if cell is None:
                layout = (paragraph_index,)
            elif len(cell) == 2 and table_counts[paragraph_index] == 1:
                layout = (paragraph_index, *cell)
        memos[index] = replace(memo, location_hint=anchors.hints.get(memo.field_id, ()),
                               layout_address=layout)
    return fields, memos, field_ids, {
        index: (*span, index in complex_layouts) for index, span in line_caches.items()}


def _reject_doctype():
    raise ValueError("DTD가 포함된 HWPX 문서를 열 수 없습니다.")


def _check_encryption(package, names):
    manifest = "META-INF/manifest.xml"
    if manifest not in names:
        return
    if package.getinfo(manifest).file_size > _SECTION_LIMIT:
        raise ValueError("HWPX 파일 목록이 너무 큽니다.")

    def inspect(tag, _attributes):
        if tag.rsplit(" ", 1)[-1] == "encryption-data":
            raise ValueError("암호화된 HWPX 문서는 열 수 없습니다.")

    parser = expat.ParserCreate(namespace_separator=" ")
    parser.StartDoctypeDeclHandler = lambda *_: _reject_doctype()
    parser.StartElementHandler = inspect
    parser.Parse(package.read(manifest), True)


def embedded_preview(path):
    """Read the optional HWPX first-page PNG without laying out the document."""
    if not is_hwpx(path):
        return None
    try:
        with ZipFile(path) as package:
            entry = package.getinfo("Preview/PrvImage.png")
            if entry.flag_bits & 1 or not 24 <= entry.file_size <= 8 * 1024**2:
                return None
            _check_encryption(package, package.namelist())
            with package.open(entry) as stream:
                header = stream.read(24)
                if len(header) != 24 or header[:16] != b"\x89PNG\r\n\x1a\n\0\0\0\rIHDR":
                    return None
                width, height = struct.unpack(">II", header[16:24])
                if not (1 < width <= 2048 and 1 < height <= 2048):
                    return None
                return header + stream.read()
    except HWPX_ERRORS + (KeyError,):
        return None


def _revision(path):
    stat = os.stat(path)
    return stat.st_dev, stat.st_ino, stat.st_size, stat.st_mtime_ns


class HwpDocument:
    """Read-only descriptor for an HWP 5.x (OLE2 CFB) file rendered via rhwp.exe."""

    fields = ()
    memos = ()
    section_names = ()
    signed = False
    editable = False

    def __init__(self, path):
        self.path = os.path.abspath(path)
        if not os.path.isfile(self.path):
            raise ValueError("HWP 파일을 찾을 수 없습니다.")
        if os.path.getsize(self.path) > _PACKAGE_LIMIT:
            raise ValueError("지원 범위를 벗어난 HWP 파일입니다.")
        with open(self.path, "rb") as stream:
            header = stream.read(len(_OLE2_MAGIC))
        if header != _OLE2_MAGIC:
            raise ValueError("유효한 HWP 문서가 아닙니다.")
        self.revision = _revision(self.path)

    def _check_revision(self):
        if _revision(self.path) != self.revision:
            raise ValueError("다른 프로그램에서 파일이 바뀌었습니다. 문서를 다시 열어 주세요.")


class HwpxDocument:
    @property
    def editable(self):
        return not self.signed

    def __init__(self, path):
        self.path = os.path.abspath(path)
        self.revision = _revision(self.path)
        self.fields = []
        self.memos = []
        self._field_ids = set()
        self._line_caches = {}
        with ZipFile(self.path) as package:
            entries = package.infolist()
            names = [entry.filename for entry in entries]
            if len(set(names)) != len(names) or sum(e.file_size for e in entries) > _PACKAGE_LIMIT:
                raise ValueError("지원 범위를 벗어난 HWPX 패키지입니다.")
            if any(entry.flag_bits & 1 for entry in entries):
                raise ValueError("암호화된 HWPX 문서는 열 수 없습니다.")
            if ("mimetype" not in names or package.getinfo("mimetype").file_size > 64
                    or package.read("mimetype") != b"application/hwp+zip"):
                raise ValueError("유효한 HWPX 패키지가 아닙니다.")
            _check_encryption(package, names)
            self.signed = any(name.lower().startswith("meta-inf/") and
                              "signature" in name.lower() for name in names)
            sections = sorted((int(match[1]), name) for name in names
                              if (match := _SECTION.fullmatch(name)))
            if not sections:
                raise ValueError("HWPX 본문을 찾을 수 없습니다.")
            self.section_names = tuple(name for _, name in sections)
            for _, section in sections:
                if package.getinfo(section).file_size > _SECTION_LIMIT:
                    raise ValueError("HWPX 본문 구역이 너무 큽니다.")
                fields, memos, field_ids, line_caches = _read_section(section, package.read(section))
                self.fields.extend(fields)
                self.memos.extend(memos)
                self._field_ids.update(field_ids)
                self._line_caches[section] = line_caches
        self._check_revision()

    def _check_revision(self):
        if _revision(self.path) != self.revision:
            raise ValueError("다른 프로그램에서 파일이 바뀌었습니다. 문서를 다시 열어 주세요.")

    def snapshot(self, path):
        self._check_revision()
        shutil.copyfile(self.path, path)
        self._check_revision()
        base = copy(self)
        base.path = str(path)
        base.revision = _revision(path)
        return base

    def memo_anchor(self, quote, displayed_values, context=("", "")):
        terms = quote.split()
        if not terms:
            raise ValueError("메모를 달 본문 글자를 선택해 주세요.")
        pattern = re.compile(r"\s+".join(map(re.escape, terms)))
        matches = self._anchor_matches(pattern, displayed_values)
        if not matches:
            # The preview PDF can split a single HWPX word into separate glyphs.
            compact = "".join(terms)
            pattern = re.compile(r"\s*".join(map(re.escape, compact)))
            matches = self._anchor_matches(pattern, displayed_values)
        if len(matches) > 1:
            before, after = (" ".join(part.split()) for part in context)
            scores = []
            for row, start, end, anchor in matches:
                left = " ".join(anchor[:start].split())
                right = " ".join(anchor[end:].split())
                scores.append((bool(left and before.endswith(left)) +
                               bool(right and after.startswith(right))))
            best = max(scores)
            if best and scores.count(best) == 1:
                matches = [matches[scores.index(best)]]
        if len(matches) != 1:
            raise ValueError("본문에서 위치를 하나로 확인할 수 있는 글자를 선택해 주세요.")
        if self.fields[matches[0][0]].memo_ids:
            raise ValueError("이미 메모가 있는 글자에는 새 메모를 겹쳐 달 수 없습니다.")
        return matches[0]

    def _anchor_matches(self, pattern, displayed_values):
        matches = []
        for row, field in enumerate(self.fields):
            anchor = displayed_values.get(row, field.text)
            matches.extend((row, match.start(), match.end(), anchor) for match in pattern.finditer(anchor))
        return matches

    def new_memo(self, anchor, text, author, pending, values=None):
        number = max((memo.number for memo in (*self.memos, *pending)), default=0) + 1
        used = self._field_ids.union(str(memo.field_id) for memo in pending)
        field_id = uuid4().int & 0x7fffffff
        while not field_id or str(field_id) in used:
            field_id = uuid4().int & 0x7fffffff
        created = datetime.now().isoformat(timespec="seconds") + "Z"
        filetime = time.time_ns() // 100 + 116444736000000000
        memo = NewHwpxMemo(*anchor, normalize_memo(text), author, field_id, number, created, filetime)
        field = self.fields[memo.row]
        value = (values or {}).get(memo.row, field.text)
        self._insert_memos(field, value, [item for item in pending if item.row == memo.row] + [memo])
        return memo

    def _save_patches(self, values, memo_texts, new_memos):
        by_section = {}
        expected_fields = []
        anchored = {}
        added_controls = {}
        changed_text = set()
        for memo in new_memos:
            anchored.setdefault(memo.row, []).append(memo)
        for row, field in enumerate(self.fields):
            value = values.get(row, field.text)
            section = field.section
            paragraph = section, field.paragraph
            if value != field.text:
                changed_text.add(paragraph)
            if row in anchored:
                replacement, parts = self._insert_memos(field, value, anchored[row])
                start = field.start - len(field.opening)
                by_section.setdefault(section, []).append((start, field.closing_end, replacement))
                offsets = added_controls.setdefault(paragraph, [])
                if value == field.text:
                    for memo in anchored[row]:
                        start, end = memo.offsets(value)
                        offsets.extend(field.layout_offset + _utf16_units(value[:point])
                                       for point in (start, end))
            else:
                parts = [value]
                if value != field.text:
                    by_section.setdefault(section, []).append(
                        (field.start, field.end, field.replacement(value)))
            expected_fields.extend((section, field.cell, part) for part in parts)

        for (section, paragraph), offsets in added_controls.items():
            span = self._line_caches[section].get(paragraph)
            if span is not None:
                start, end, complex_layout = span
                if (section, paragraph) in changed_text:
                    replacement = b""
                else:
                    replacement = _LineCacheUpdate(None if complex_layout else tuple(sorted(offsets)))
                by_section[section].append((start, end, replacement))
        expected_memos = []
        for index, memo in enumerate(self.memos):
            text = normalize_memo(memo_texts.get(index, memo.text))
            if text != memo.text:
                if not memo.editable:
                    raise ValueError("서식이나 개체가 섞인 메모는 읽기 전용입니다.")
                by_section.setdefault(memo.section, []).append(
                    (*memo.body_span, memo.replacement(text)))
            expected_memos.append((memo.section, memo.number, memo.author, text))
        expected_memos.extend((self.fields[memo.row].section, memo.number, memo.author, memo.text)
                              for memo in new_memos)
        return by_section, expected_fields, Counter(expected_memos)

    @staticmethod
    def _insert_memos(field, value, memos):
        if field.empty_tag or field.memo_ids:
            raise ValueError("이 글자에는 메모를 달 수 없습니다.")
        field.replacement(value)  # Validate ordinary body text before splitting its XML element.
        prefix = _name(field.opening).removesuffix(b"t")
        parts, xml = [], []
        cursor = 0

        def append_text(text):
            if text:
                parts.append(text)
                xml.append(_element(field.opening, escape(text).encode()))

        ordered = sorted((*memo.offsets(value), index, memo) for index, memo in enumerate(memos))
        for start, end, _index, memo in ordered:
            if start < cursor or start == end:
                raise ValueError("메모가 겹치거나 메모를 단 글자가 비어 있습니다.")
            append_text(value[cursor:start])
            begin, close = memo.markers(prefix)
            xml.append(begin)
            append_text(value[start:end])
            xml.append(close)
            cursor = end
        append_text(value[cursor:])
        return b"".join(xml), parts

    def save(self, values, *, memo_texts=None, new_memos=(), destination=None):
        target = destination if destination is not None else self
        if self.signed or target.signed:
            raise ValueError("전자서명된 HWPX 문서는 읽기 모드에서만 열 수 있습니다.")
        self._check_revision()
        target._check_revision()
        by_section, expected_fields, expected_memos = self._save_patches(
            values, memo_texts or {}, new_memos)
        if not by_section and target is self:
            return self
        descriptor, temporary = tempfile.mkstemp(
            prefix=".leaflet-", suffix=".hwpx", dir=Path(target.path).parent)
        os.close(descriptor)
        try:
            with ZipFile(self.path) as source, ZipFile(temporary, "w") as output:
                output.comment = source.comment
                for entry in source.infolist():
                    changes = by_section.get(entry.filename)
                    if changes:
                        data = source.read(entry)
                        slices = []
                        cursor = 0
                        for start, end, replacement in sorted(changes, key=lambda change: change[0]):
                            if start < cursor:
                                raise ValueError("서로 겹치는 HWPX 변경을 저장할 수 없습니다.")
                            if isinstance(replacement, _LineCacheUpdate):
                                replacement = replacement.apply(data[start:end])
                            slices.extend((data[cursor:start], replacement))
                            cursor = end
                        slices.append(data[cursor:])
                        output.writestr(entry, b"".join(slices))
                    else:
                        with source.open(entry) as original, output.open(entry, "w") as copied:
                            shutil.copyfileobj(original, copied)
            updated = HwpxDocument(temporary)
            if [(field.section, field.cell, field.text) for field in updated.fields] != expected_fields:
                raise ValueError("변경한 텍스트를 저장 파일에서 확인할 수 없습니다.")
            if Counter((memo.section, memo.number, memo.author, memo.text)
                       for memo in updated.memos) != expected_memos:
                raise ValueError("변경한 메모를 저장 파일에서 확인할 수 없습니다.")
            target._check_revision()
            os.replace(temporary, target.path)
            updated.path = target.path
            return updated
        finally:
            Path(temporary).unlink(missing_ok=True)
