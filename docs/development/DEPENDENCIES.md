# Dependency updates / 라이브러리 업데이트

The verified build versions are pinned in [`packaging/requirements-build.txt`](../../packaging/requirements-build.txt).
Run `python -m tools.ci.run_tests` with output redirected to a file; inspect failing
cases only. After library changes, verify a packaged GPU page and actual OCR,
and compare installation size. Preserve the independent OCR DLL directory.

2026-12-30 update (`1.45.0` development):

- Upgraded the standalone Qt 6 SDK from `6.8.3` to **`6.12.1 LTS`** (`win64_msvc2022_64`, installed via `tools/build/install_qt.py` wrapping `aqtinstall==3.3.0` with a Qt 6.12 split-repository path shim and `--archives qtbase qtsvg qttools`). Deployed Qt 6.12.1 runtime DLLs and plugins total **30.63 MiB** after sharing `../Qt6Core.dll` with `ocr/leaflet-ocr.exe` (`/DELAYLOAD:Qt6Core.dll` + `QT_NO_VERSION_TAGGING` with Win32 preload, mirroring `../mupdfcpp64.dll`; saved `10.02 MiB`).
- Upgraded **PyMuPDF** from `2.1` to **`2.3`** (bundled **MuPDF `1.28.6 → 1.28.7`**), **ONNX Runtime** from `1.31.1` to **`1.32.0`**, **NumPy** from `2.5.4` to **`2.6.0`**, and the slim **rhwp** engine from `0.9.1` to **`0.9.3`** (`21,458,432 B → 22,000,640 B`, `20.46 MiB → 20.98 MiB`).
- Added `actions/cache@v6` for `native/bin/rhwp.exe` and `native/bin/rhwp-legal` (keyed by `hashFiles('tools/build/prepare_rhwp.py')`) in `.github/workflows/release.yml` and `.github/workflows/msix.yml` to avoid rebuilding `rhwp` (~15 min) when unchanged.
- Rebuilt `native/bin/leaflet_mupdf_path.dll` (0 warnings under `/W4 /WX`), `native/bin/rhwp.exe`, and `native/bin/qt_shell/{leaflet-qt,leaflet-editor,leaflet-ocr}.exe` (0 C++ warnings), and updated `native/build_qt_shell.bat` / `tools/build/compile_translations.py` to select Qt versions semantically and pass `--force` to `windeployqt.exe`.
- Staged pure-native `dist/Leaflet` payload size is **137.0 MiB** (down from `147.0 MiB` before `ocr/Qt6Core.dll` deduplication; `+0.5 MiB` vs `136.5 MiB` in `1.44.0`). All 75 upstream source archive URLs verified HTTP 200, and all isolated CI verification suites passed.

2026-12-24 update (`1.41.6`):

- Distributed desktop builds removed PyQt5 and switched to the standalone Qt 6.8.3 MSVC 64-bit SDK (`aqtinstall==3.3.0`, built via `native\build_qt_shell.bat`).
- Bundled offline Korean RapidOCR models (`PP-OCRv6_det_small.onnx`, `ch_ppocr_mobile_v2.0_cls_mobile.onnx`, `korean_PP-OCRv5_rec_mobile.onnx` with SHA-256 verification) and the `rhwp.exe` engine for read-only `.hwp`/`.hwpx` viewing.
- Removed unused runtime payloads: `dxcompiler.dll`, `dxil.dll`, unused layout ONNX models, duplicate `_path_packer`, and editor-side `numpy`. Final official `v1.41.6` installer size is **107.34 MiB** (`112,552,287 B`), down from `130.17 MiB` in `v1.41.5` and `140.29 MiB` in `v1.41.3`.

2026-11-04 update: Pillow 13.0.0, NumPy 2.5.4, ONNX Runtime 1.31.1,
RapidOCR 3.10.0, PyInstaller 6.22.3, hooks 2026.9, PyQt5-sip 12.20.0,
certifi 2026.10.23 and setuptools 84.2.1. Local pip is updated to 26.3.

PyQt5 5.15.11 and OpenCV headless 5.0.0.93 are already current.
PyMuPDF is upgraded to 2.1 (MuPDF 1.28.6), with pymupdf_layout 2.1 and
pymupdf4llm 2.1. Rebuild `native/build_mupdf_path.py` whenever the MuPDF SDK
changes; do not reuse a bridge compiled for 1.28.2.

Reading-order copy invokes a one-shot headless layout process. Ordinary PDF
viewing does not import the AI model or ONNX Runtime. The worker reuses the
OCR package's ONNX Runtime, uses two inference threads with idle spinning
disabled, and exits after each request. Only the three default ONNX models
(about 13.6 MiB) and their configuration are packaged; unused model variants
are omitted. There is no network service or model download for layout.

RapidOCR 3.10.0 directly depends on headless OpenCV. Earlier releases requested
regular OpenCV, so build scripts still remove any leftover regular wheel and
restore the pinned headless wheel. Both distributions own `cv2`; do not retain
both in one environment. `pip check` passes with the updated versions.

Packaged validation passed with a cold Korean OCR model cache, actual Korean
recognition and the GPU worker. Before the PDF 2.1 migration, installation payload was about 358 MiB (about
5 MiB more than before dependency updates; about 54 MiB below the original
412 MiB). Preserve Python SSL trust-policy sidecar data when the build runtime
references it: missing data prevented SSLContext creation in local frozen builds.
`runtime_ssl_datas()` copies this file without changing certificate verification.


### Frozen layout worker

Copy `pymupdf/layout` Python sources and model data without importing the
package during GUI dependency analysis. Otherwise PyInstaller's inspection
process imports both Qt and ORT and can crash. Collect `pymupdf.features`
explicitly, including its `_features` extension.

`tools/build/rth_headless_workers.py` runs before the standard Qt runtime hook.
For headless PDF/OCR/GPU jobs it suppresses embedded qt.conf initialization,
which otherwise imports QtCore before the application's entry-point branches.
Normal GUI initialization keeps the standard hook. The layout worker rejects
an unexpectedly loaded QtCore rather than loading ORT into that process.

Final 1.38.0 validation: 844 tests; packaged ACB 2015/2019 GPU scenes at fit
and 800%; layout copy without dropped/duplicated words; mixed Korean/English/
digits OCR; ordinary GUI startup without ORT. Final uncompressed GUI + OCR
payload is 373.4 MiB. This is approximately 15.5 MiB above the pre-layout
updated package and 39 MiB below the original 412 MiB installation payload.
