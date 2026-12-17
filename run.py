"""콘솔 표시 실행 — 개발/디버그용. 평소 사용은 run.pyw."""
import sys

from pdfeditor.dev_startup import ensure_project_environment, maybe_launch_native_qt

ensure_project_environment(__file__)
maybe_launch_native_qt(__file__, default=True)

if "--qt" in sys.argv[1:]:
    from pdfeditor.qt_reader import main as qt_main
    raise SystemExit(qt_main())

from tools.build.compile_translations import compile_catalogs
compile_catalogs(changed_only=True)

from pdfeditor.__main__ import main

main(development=True)
