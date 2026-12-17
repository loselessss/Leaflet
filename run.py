"""콘솔 표시 실행 — 개발/디버그용. 평소 사용은 run.pyw."""
import importlib
from pathlib import Path
import sys

from pdfeditor.dev_startup import ensure_project_environment, maybe_launch_native_qt

ensure_project_environment(__file__)
maybe_launch_native_qt(__file__, default=True)

if not getattr(sys, "frozen", False):
    if "--qt" in sys.argv[1:]:
        raise SystemExit(importlib.import_module("pdfeditor.qt_reader").main())
    if (Path(__file__).resolve().parent / "tools" / "build" / "compile_translations.py").is_file():
        importlib.import_module("tools.build.compile_translations").compile_catalogs(changed_only=True)

from pdfeditor.__main__ import main

main(development=True)
