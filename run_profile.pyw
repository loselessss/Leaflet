"""Leaflet과 함수 검사기를 콘솔 없이 여는 개발용 실행기."""
import sys

from pdfeditor.dev_startup import ensure_project_environment

if __name__ == "__main__":
    ensure_project_environment(__file__, windowless=True)

    from pdfeditor.__main__ import main

    sys.argv[1:1] = ["--profile", "--prefer-dx12"]
    main(allow_residency=False, development=True)
