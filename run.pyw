"""콘솔 없이 새 개발 프로세스 실행 — 기존 트레이 연결·상주 제외."""
import sys

from pdfeditor.dev_startup import ensure_project_environment, maybe_launch_native_qt

ensure_project_environment(__file__, windowless=True)
maybe_launch_native_qt(__file__, default=True, windowless=True)

if "--qt" in sys.argv[1:]:
    from pdfeditor.qt_reader import main as qt_main
    raise SystemExit(qt_main())

from tools.build.compile_translations import compile_catalogs
compile_catalogs(changed_only=True)

from pdfeditor.__main__ import main

main(allow_residency=False)
