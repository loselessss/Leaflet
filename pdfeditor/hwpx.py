"""Read and update plain text runs in an HWPX package."""

from dataclasses import dataclass
import os
from pathlib import Path
import re
import shutil
import struct
import sys
import tempfile
from xml.parsers import expat
from xml.sax.saxutils import escape
from zipfile import BadZipFile, ZipFile


_PARAGRAPH = "http://www.hancom.co.kr/hwpml/2011/paragraph "
_SECTION_ROOT = "http://www.hancom.co.kr/hwpml/2011/section sec"
_SECTION = re.compile(r"Contents/section([0-9]+)\.xml")
_TAG = re.compile(rb"""<(?:[^>"']|"[^"]*"|'[^']*')*>""")
_SECTION_LIMIT = 32 * 1024**2
_PACKAGE_LIMIT = 512 * 1024**2
HWPX_ERRORS = (BadZipFile, expat.ExpatError, OSError, ValueError, RuntimeError)


def is_hwpx(path):
    return Path(path).suffix.lower() == ".hwpx"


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

    def replacement(self, value):
        if any(ord(char) < 32 or 0xD800 <= ord(char) <= 0xDFFF
               or ord(char) in (0xFFFE, 0xFFFF) for char in value):
            raise ValueError("텍스트는 줄바꿈이나 제어 문자 없이 입력하세요.")
        contents = escape(value).encode("utf-8")
        if self.empty_tag is None:
            return contents
        name = self.empty_tag[1:].split(None, 1)[0].rstrip(b"/>")
        return self.empty_tag[:-2] + b">" + contents + b"</" + name + b">"


def _read_runs(section, data):
    # Byte offsets preserve namespace prefixes, formatting, and every XML node
    # outside the edited text. HWPX section XML is normally UTF-8.
    data.decode("utf-8")
    parser = expat.ParserCreate("UTF-8", namespace_separator=" ")
    parser.StartDoctypeDeclHandler = lambda *_: _reject_doctype()
    stack = []
    fields = []
    paragraph = 0
    pending = None
    parts = []

    def start(tag, _attributes):
        nonlocal paragraph, pending
        if not stack and tag != _SECTION_ROOT:
            raise ValueError("지원하지 않는 HWPX 본문입니다.")
        name = tag.removeprefix(_PARAGRAPH)
        if name == "p":
            paragraph += 1
        if pending is not None:
            # Tabs, line breaks, field boundaries and inline objects stay intact.
            pending = None
        body = len(stack) == 3
        table_cell = stack[-4:-2] == ["tc", "subList"]
        if name == "t" and stack[-2:] == ["p", "run"] and (body or table_cell):
            position = parser.CurrentByteIndex
            opening = _TAG.match(data, position)
            if opening is None:
                raise ValueError("HWPX 텍스트 위치를 확인할 수 없습니다.")
            empty = opening.group() if opening.group().endswith(b"/>") else None
            pending = (position if empty else opening.end(), empty)
            parts.clear()
        stack.append(name)

    def end(tag):
        nonlocal pending
        if tag == _PARAGRAPH + "t" and pending is not None:
            position, empty = pending
            end_position = position + len(empty) if empty else parser.CurrentByteIndex
            text = "".join(parts)
            if not any(ord(char) < 32 for char in text):
                fields.append(TextRun(section, paragraph, "tc" in stack, text,
                                      position, end_position, empty))
            pending = None
        stack.pop()

    def characters(text):
        if pending is not None:
            parts.append(text)

    parser.StartElementHandler = start
    parser.EndElementHandler = end
    parser.CharacterDataHandler = characters
    def keep_markup(*_args):
        nonlocal pending
        pending = None
    parser.CommentHandler = keep_markup
    parser.ProcessingInstructionHandler = keep_markup
    parser.Parse(data, True)
    return fields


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


class HwpxDocument:
    def __init__(self, path):
        self.path = os.path.abspath(path)
        self.revision = _revision(self.path)
        self.fields = []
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
            for _, section in sections:
                if package.getinfo(section).file_size > _SECTION_LIMIT:
                    raise ValueError("HWPX 본문 구역이 너무 큽니다.")
                self.fields.extend(_read_runs(section, package.read(section)))
        self._check_revision()

    def _check_revision(self):
        if _revision(self.path) != self.revision:
            raise ValueError("다른 프로그램에서 파일이 바뀌었습니다. 문서를 다시 열어 주세요.")

    def save(self, values):
        if self.signed:
            raise ValueError("전자서명된 HWPX 문서는 읽기 모드에서만 열 수 있습니다.")
        self._check_revision()
        by_section = {}
        for row, value in values.items():
            field = self.fields[row]
            if field.text != value:
                by_section.setdefault(field.section, []).append((field, field.replacement(value)))
        if not by_section:
            return self
        descriptor, temporary = tempfile.mkstemp(
            prefix=".leaflet-", suffix=".hwpx", dir=Path(self.path).parent)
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
                        for field, replacement in sorted(changes, key=lambda change: change[0].start):
                            slices.extend((data[cursor:field.start], replacement))
                            cursor = field.end
                        slices.append(data[cursor:])
                        output.writestr(entry, b"".join(slices))
                    else:
                        with source.open(entry) as original, output.open(entry, "w") as copied:
                            shutil.copyfileobj(original, copied)
            updated = HwpxDocument(temporary)
            if len(updated.fields) != len(self.fields) or any(
                    updated.fields[row].text != value for row, value in values.items()):
                raise ValueError("변경한 텍스트를 저장 파일에서 확인할 수 없습니다.")
            self._check_revision()
            os.replace(temporary, self.path)
            updated.path = self.path
            return updated
        finally:
            Path(temporary).unlink(missing_ok=True)
