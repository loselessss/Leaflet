"""Open the two ACB2015 vector spans in the experimental DX12 viewer."""
from pdfeditor.dev_startup import ensure_project_environment

if __name__ == "__main__":
    ensure_project_environment(__file__)
    from tools.dx12_viewer import main

    raise SystemExit(main())
