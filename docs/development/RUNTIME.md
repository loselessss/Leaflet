# Development runtime

Built with C++ Qt 6 (`native/bin/qt_shell/leaflet-qt.exe`), Rust GPU scene compiler,
MuPDF bridge, DX12/Direct2D renderers, native editor/OCR workers (`leaflet-editor.exe`, `leaflet-ocr.exe`), and `rhwp.exe` (HWP/HWPX).

`run.py` and `run_profile.pyw` select the repository's `.venv` interpreter
when present via `pdfeditor/dev_startup.py`, then launch the compiled `leaflet-qt.exe`
shell with the pending QA version marker (`[QA VERSION]`) on the home screen and window title.
Packaged and embedded launches retain their own runtimes.
During dev/QA runs (`LEAFLET_QA_VERSION` set), in-session RAM caches remain enabled while the GPU scene SQLite disk cache, home preview disk cache, and DirectStorage scratch cache are bypassed.

`run.py` opens the development build with a console, and `run_profile.pyw` (or `python run.py --profile`) launches without a console alongside the out-of-process function inspector (`--profile-inspector`). Leaflet exits when its last window closes.

Before launching from source after changing the desktop shell, rebuild and deploy
`native/bin/qt_shell/leaflet-qt.exe` using `native\build_qt_shell.bat`. Rebuild the
Rust extension and GPU scene worker with `python native/build_path_packer.py`, and
the MuPDF bridge with `python native/build_mupdf_path.py`.

Useful diagnostic environment variables:

- `LEAFLET_RENDER_BACKEND` (`auto`, `gpu`, `cpu`): override the display renderer for one launch.
- `LEAFLET_CPU_WORKERS` (`1`–`8`): override the `--raster-worker` process pool size (default `clamp(cores / 2, 2, 4)`).
- `LEAFLET_SCENE_PREFETCH=0`: disable background page preparation when diagnosing page transitions.

See [source and build instructions](SOURCE_CODE.md),
[reader integration](../architecture/READER_INTEGRATION.md),
[Windows rendering](../architecture/WINDOWS_RENDERING_BACKEND.md), and
[MSIX packaging](MSIX.md).
