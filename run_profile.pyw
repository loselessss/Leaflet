"""Leaflet과 함수 검사기를 콘솔 없이 여는 개발용 실행기."""
import importlib
from pathlib import Path
import sys

from pdfeditor.dev_startup import ensure_project_environment, maybe_launch_native_qt

if __name__ == "__main__":
    ensure_project_environment(__file__, windowless=True)
    maybe_launch_native_qt(__file__, default=True, windowless=True)

    if (
        not getattr(sys, "frozen", False)
        and (Path(__file__).resolve().parent / "tools" / "build" / "compile_translations.py").is_file()
    ):
        importlib.import_module("tools.build.compile_translations").compile_catalogs(changed_only=True)

    from pdfeditor.__main__ import main

    sys.argv[1:1] = ["--profile", "--prefer-dx12"]
    main(allow_residency=False, development=True)
