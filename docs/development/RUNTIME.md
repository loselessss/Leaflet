# Development runtime


Built with Python, PyQt5, PyMuPDF, Direct2D, and RapidOCR.

`run.py` and `run.pyw` select the repository's `.venv` interpreter, when present,
before importing GUI/native modules. This prevents Windows' default Python from
loading a different MuPDF version than the native bridge was built against.
Without a local `.venv`, build native modules against the explicitly selected Python's SDK.
Packaged and embedded launches retain their own runtimes.

`run.py` opens the development build with a console, and `run.pyw` opens it
without one. Leaflet exits when its last window closes. Open the function
inspector with `python run.py --profile` or `python run_profile.pyw`.

Source windows opened through `app.py` bypass the disk cache for document GPU scenes and first-page previews. RAM caching and home thumbnails are available during source runs. Packaged windows use the saved disk cache preference.

Run `python native/build_path_packer.py` after changing Rust prefetch or scene code so the development launcher uses the matching extension and scene worker. When diagnosing page transitions, `LEAFLET_SCENE_PREFETCH=0` disables background page preparation for that launch.

See [source and build instructions](../../SOURCE_CODE.md),
[reader integration](../architecture/READER_INTEGRATION.md),
[Windows rendering](../architecture/WINDOWS_RENDERING_BACKEND.md), and
[MSIX packaging](MSIX.md).
