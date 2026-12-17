"""Qt catalogs for English and Korean UI. Translate labels at creation only."""

import os
import re
from pathlib import Path



DEFAULT_LANGUAGE = "en"
SUPPORTED_LANGUAGES = ("en", "ko")
_language = DEFAULT_LANGUAGE


_catalogs = {}


def _catalog(code):
    # Qt may destroy the native translators when a host tears down QApplication.
    from PyQt5 import sip
    cached = _catalogs.get(code)
    if cached is not None and not sip.isdeleted(cached):
        return cached
    from PyQt5.QtCore import QTranslator
    translator = QTranslator()
    path = Path(__file__).with_name("catalogs") / f"leaflet_{code}.qm"
    if not translator.load(str(path)):
        raise RuntimeError(f"Cannot load Leaflet translations: {path}")
    _catalogs[code] = translator
    return translator


def _lookup(context, source):
    return _catalog(_language).translate(context, source.encode("utf-8")) or source


def language():
    return _language


def set_language(code):
    global _language
    from PyQt5.QtCore import QCoreApplication
    code = (code or DEFAULT_LANGUAGE).lower().split("-", 1)[0]
    _language = code if code in SUPPORTED_LANGUAGES else DEFAULT_LANGUAGE
    app = QCoreApplication.instance()
    if app is not None and hasattr(app, "_leaflet_catalog"):
        _attach(app)
    return _language


def _attach(app):
    current = getattr(app, "_leaflet_catalog", None)
    selected = _catalog(_language)
    if current is not selected:
        if current is not None:
            app.removeTranslator(current)
        app.installTranslator(selected)
        app._leaflet_catalog = selected
    return selected


def install(app, language_code=None):
    if language_code is None:
        from . import settings
        language_code = os.environ.get("SPDF_UI_LANGUAGE") or settings.ui_language()
    set_language(language_code)
    return _attach(app)


def localize(english, korean=None, *, context="Leaflet"):
    if _language == "en":
        return english
    return _catalog("ko").translate(context, english.encode("utf-8")) or korean or english


def localize_qt_standard_button(text):
    return _lookup("QPlatformTheme", text) if _language == "ko" else text


def tr(text):
    if not isinstance(text, str) or _language != "en" or not text:
        return text
    translated = _catalog("en").translate("LeafletKorean", text.encode("utf-8"))
    if translated:
        return translated
    for pattern, replacement in _PATTERNS:
        match = pattern.match(text)
        if match:
            return replacement(match)
    return text


_PATTERNS = (
    (re.compile(r"^v(.+) — PDF 보기 · 주석 · OCR$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^(.+)\(으\)로 돌아가기$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1).lstrip("← ")),
    (re.compile(r"^(\d+)쪽$"), lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^(\d+) / (\d+)쪽$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % (m.group(1), m.group(2))),
    (re.compile(r"^(\d+)개 단어 선택 — Ctrl\+C로 복사$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^복사됨 \((\d+)자\)$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^저장됨: (.+)$"), lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^그림 PDF로 저장됨: (.+)$"), lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^추출됨: (.+)$"), lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^검색 결과 없음: (.+)$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^메모 모아보기 \((\d+)\)$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^(\d+)페이지$"), lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^(\d+)쪽 — (.+)$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % (m.group(1), m.group(2))),
    (re.compile(r"^(\d+)건$"), lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^(\d+)쪽 크기를 읽을 수 없습니다\.$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^(\d+)쪽 인쇄 준비 중…$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^(\d+)쪽을 프린터로 보냈습니다$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^선택한 (\d+)개 페이지를 삭제할까요\?\n\(Ctrl\+Z로 되돌릴 수 있습니다\.\)$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^(\d+)쪽을 삭제할까요\? \(Ctrl\+Z로 되돌릴 수 있습니다\)$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^(\d+)개 페이지 삭제$"), lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^(\d+)개 페이지를 (\d+)페이지 위치로 이동$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % (m.group(1), m.group(2))),
    (re.compile(r"^(\d+)쪽 → (\d+)쪽으로 이동$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % (m.group(1), m.group(2))),
    (re.compile(r"^(\d+)개 파일에서 (\d+)페이지 추가$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % (m.group(2), m.group(1))),
    (re.compile(r"^(\d+)개 파일, (\d+)페이지 병합됨$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % (m.group(2), m.group(1))),
    (re.compile(r"^(\d+)개 PDF로 분리됨: (.+)$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % (m.group(1), m.group(2))),
    (re.compile(r"^OCR 완료 — (\d+)개 텍스트 블록 인식 \(저장해야 파일에 반영됩니다\)$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^현재 Leaflet (.+)가 최신 버전입니다\.$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^Leaflet (.+) 업데이트가 있습니다\.\n자세히 볼까요\?$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^Leaflet (.+) 업데이트가 있습니다\.$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^Windows PDF 기본 앱: <b>(.+)</b>$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^(.+) 설정을 변경했습니다\.\n브라우저를 완전히 종료한 뒤 다시 실행하세요\.$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^파일이 이동되었거나 삭제되었습니다:\n(.+)$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^저장할 수 없습니다\.\n\n(.+)$", re.DOTALL),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^파일을 열 수 없습니다\.\n\n(.+)$", re.DOTALL),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^편집 중인 문서를 옮길 수 없습니다\.\n\n(.+)$", re.DOTALL),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^임시 문서를 읽을 수 없습니다\.\n\n(.+)$", re.DOTALL),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^탭 이동용 임시 저장에 실패했습니다: (.+)$", re.DOTALL),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^PDF 열기 설정을 변경하지 못했습니다\.\n\n(.+)$", re.DOTALL),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^현재 파일을 찾을 수 없습니다\.\n(.+)$", re.DOTALL),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^Windows 탐색기를 열 수 없습니다\.\n\n(.+)$", re.DOTALL),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^(.+) 파일의 비밀번호를 입력하세요\.$", re.DOTALL),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^메모 편집: (.+)$", re.DOTALL), lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^같은 이름의 파일 (\d+)개가 있습니다\. 모두 덮어쓸까요\?$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^PDF를 추가할 수 없습니다\.\n\n(.+)$", re.DOTALL),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^PDF를 병합할 수 없습니다\.\n\n(.+)$", re.DOTALL),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^(\d+)개 파일을 저장한 뒤 중단되었습니다\.\n\n(.+)$", re.DOTALL),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % (m.group(1), m.group(2))),
    (re.compile(r"^OCR 중 오류가 발생했습니다\.\n\n(.+)$", re.DOTALL),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^OCR 프로세스를 시작할 수 없습니다: (.+)$", re.DOTALL),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^OCR 작업 프로세스가 시작하자마자 종료되었습니다\(종료 코드 (.+)\)\.$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^VL 모델 다운로드에 실패했습니다\.\n\n(.+)$", re.DOTALL),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^VL을 쓸 수 없습니다 — 빠진 것: (.+)$", re.DOTALL),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^잘못된 작업 입력: (.+)$", re.DOTALL),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^OCR 초기화 실패: (.+)$", re.DOTALL),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^(\d+)번째 출력 범위가 비어 있습니다\.$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^올바르지 않은 페이지 범위: (.+)$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^페이지 범위의 시작이 끝보다 큽니다: (.+)$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^페이지 범위는 1-(\d+) 사이여야 합니다: (.+)$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % (m.group(1), m.group(2))),
    (re.compile(r"^알 수 없는 Fluent 아이콘: (.+)$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^알 수 없는 상호작용 모드: (.+)$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^지원하지 않는 버전 형식입니다: (.+)$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^GitHub 릴리스 정보를 확인하지 못했습니다: (.+)$", re.DOTALL),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^GitHub 릴리스 응답을 읽지 못했습니다: (.+)$", re.DOTALL),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^업데이트 다운로드에 실패했습니다: (.+)$", re.DOTALL),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^업데이트 설치 파일을 실행하지 못했습니다: (.+)$", re.DOTALL),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
    (re.compile(r"^설치 파일 크기가 다릅니다: (.+) / (.+) bytes$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % (m.group(1), m.group(2))),
    (re.compile(r"^NVIDIA GPU\((.+), (.+)GB\) \+ RAM (.+)GB — VL에 적합합니다\.$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.groups()),
    (re.compile(r"^GPU\((.+), (.+)GB\)가 있으나 여유가 크지 않습니다 — 동작은 하지만 느리거나 메모리 부족이 날 수 있습니다\.$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % (m.group(1), m.group(2))),
    (re.compile(r"^(.+), RAM (.+)GB — GPU 가속을 못 써 VL이 매우 느립니다\(페이지당 수십 초~분\)\. 켜놓고 기다리는 배경 작업이면 쓸 수 있지만, 평소엔 RapidOCR을 권합니다\.$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % (tr(m.group(1)), m.group(2))),
    (re.compile(r"^지원하지 않는 브라우저입니다: (.+)$"),
     lambda m: _lookup("LeafletPattern", m.re.pattern) % m.group(1)),
)
