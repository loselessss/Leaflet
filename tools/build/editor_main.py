import sys

if "--pdf-raster-worker" in sys.argv:
    from pdfeditor.pdf_raster_worker import main
else:
    from pdfeditor.native_editor_worker import main

if __name__ == "__main__":
    raise SystemExit(main())
