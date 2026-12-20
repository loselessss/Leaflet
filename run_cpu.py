"""Launch the Qt 6 desktop shell."""
from pdfeditor.dev_startup import ensure_project_environment, maybe_launch_native_qt

if __name__ == "__main__":
    ensure_project_environment(__file__, windowless=False)
    import os
    os.environ["LEAFLET_RENDER_BACKEND"] = "cpu"
    maybe_launch_native_qt(__file__, default=True, windowless=False)
    from pdfeditor.__main__ import main
    main(allow_residency=False)
