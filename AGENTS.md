# Leaflet Repository Guide

## Project overview

- Leaflet is a Windows desktop PDF editor built with Python, PyQt5, and PyMuPDF.
- The user interface is Korean-first. Preserve the existing Korean UI unless localization is explicitly requested.
- `run.py` is the console development entry point; `run_profile.pyw` launches without a console with the function inspector.
- Entry points (`run.py`, `run_profile.pyw`), `LICENSE`, `PRIVACY.md` (Microsoft Store live URL), `README*.md`, and `AGENTS.md` stay at the root. Third-party notices live in `licenses/`, build and release tools in `tools/`, installer and build-requirements files in `packaging/`, and detailed documents (including `SOURCE_CODE.md`) in `docs/`; keep the root focused.
- Application code lives in `pdfeditor/`. Keep `app.py` focused on `MainWindow` composition and place feature behavior in the existing mixin/module that owns it.
- GPU surface C ABI dispatch (`GpuSurface`, `GpuScene`, `GpuBitmap`) and page prefetching live in Rust (`native/path_packer/src/gpu_surface.rs`, `reader_view/ffi.rs`, `reader_view/prefetch.rs`). Keep `pdfeditor/d2d_backend.py` isolated as a lazy fallback and test/compatibility module; production UI and reader startup must not import it eagerly.
- OCR runs out of process. Preserve the separation between the GUI process, `pdfeditor/ocr_worker_main.py`, and `pdfeditor/ocr_subprocess.py`.
- Leaflet is an independent project. Keep its feature plans, documentation and implementation focused on its own reader and editor; do not describe other applications as companion components of Leaflet.
- External applications may reuse the Leaflet reader API. Document only the Leaflet-side API contract; their features, settings, release plans and source changes are outside this repository's task scope. Do not import external application modules into the Leaflet entry point or mix their settings with `~/.spdf.json`.

## Embedded-module integration

- When another program imports Leaflet as an internal module, create its window with `pdfeditor.app.new_window(path)` or `AppWindow()` and leave `updates_enabled` at its default. Embedded mode must not create the GitHub update service, schedule automatic update checks, or expose the update menu.
- Only the standalone Leaflet entry point (`pdfeditor.__main__`, including the installed executable, `run.py`, and `run_profile.pyw`) may pass `updates_enabled=True`.
- New windows created from an existing window must inherit that window's update mode. Do not re-enable Leaflet self-updates from a host application's embedded window.
- Keep the embedded-mode behavior covered by `tests/test_embedded_mode.py` whenever startup, menus, window creation, or update handling changes.

## Design constraints

- PDF text editing replaces content within the original line or box; it is not a full reflow editor. Preserve this limitation and avoid promising layout-perfect font reproduction.
- Scanned-document editing depends on OCR coordinates and background cleanup. Keep searchable text-layer behavior intact when changing OCR or editing code.
- Keep the default RapidOCR path usable offline. Treat PaddleOCR-VL as an optional, heavier engine and do not make it a mandatory startup dependency.
- Keep expensive OCR/model imports out of the Qt GUI process when possible so startup and failure isolation remain predictable.
- Preserve undo/redo as replayable document operations based on the original document state. New editing and page operations must participate in the existing undo/redo model.
- Save through a temporary/new file and replace the destination only after a successful write. Do not introduce direct writes that can corrupt the original PDF on failure.
- Respect encrypted-PDF restrictions and existing password handling; do not bypass edit limitations silently.
- Keep rendering memory bounded for large PDFs. Avoid eager rendering or caching every page; follow the nearby-page/thumbnail caching approach.
- File-type registration must remain per-user and must not silently force Leaflet as the Windows default PDF application.

## Versioning

- The application version is defined by `APP_VERSION` in `pdfeditor/meta.py`.
- The installer version is defined by `MyAppVersion` in `packaging/installer.iss`.
- Immediately after verifying publication, advance main to the next development version as part of the release task. Do not wait for the next development change. Keep the published tag and all release artifacts including MSIX on the released version. Verify that local QA launchers show the pending version and QA marker on the home screen and window title. Reuse that pending version for subsequent work; do not increment it for every task. Keep pending changes under `Unreleased (VERSION)` / `미배포 (VERSION)` until the user requests a release.
- Choose the pending version using semantic versioning: use a patch for fixes and improvements to an existing feature, a minor for a distinct backward-compatible feature, and a major only for an intentional compatibility break. If development adds a feature requiring a higher version level, adjust the pending version accordingly. At release time, use the prepared version rather than incrementing it again without reason.
- For every user-visible change, update `docs/releases/CHANGELOG.md` (English, using section labels such as `Added`, `Improved`, `Performance`, `Fixed`, and `Other`) and `docs/releases/CHANGELOG.ko.md` (matching Korean, using `새 기능`, `개선`, `성능 개선`, `버그 수정`, and `기타`) in the same change. Keep pending changes above the newest release under `Unreleased (VERSION)` / `미배포 (VERSION)`, omitting empty sections.
- Whenever the development or release version changes, update `pdfeditor/meta.py` (`APP_VERSION`), `packaging/installer.iss` (`MyAppVersion`), both README status entries, and the pending headings in both changelogs and release notes together. Change `RELEASE_DATE` and move the pending entries to dated release headings only when the user requests a release. Preserve historical release entries. Search the repository for the previous version before committing and verify that every remaining reference is intentional.
- Verify that the application and installer versions match exactly.
- Every GitHub release note must include English and Korean guidance linking to Microsoft Store for the stable version. `tools/release/release_notes.py` appends this standard guidance inside each language section; keep the corresponding rule in `docs/releases/RELEASE_NOTE_RULES.md`.
- Installer output names use `Leaflet_Setup_{#MyAppVersion}`. Do not create or publish `sPDF_Setup_VERSION.exe` compatibility aliases for new releases.
- New installers must not create an extra `sPDF.exe` copy. Keep existing internal module names, native ABI identifiers and settings/association identities for compatibility; this naming rule applies to distributed application/installer aliases.
- Publish Leaflet installers separately. Bundle matching app source, dependency-source directions and checksum files into `Leaflet_Release_Files_VERSION.zip`; do not upload those supporting files individually. Preserve existing historical release assets unless the user asks to change them.

## Development and verification

- 버그 수정은 가능하면 정공법으로 합니다. 우회나 쉽게 가기가 필요하면 사용자에게 확인합니다.
- Prefer focused changes that follow the current module boundaries.
- Treat `README.md` as the current feature/status reference and `docs/plans/PLAN.md` as design history plus enduring constraints. When they conflict, verify against the current code and favor the newer implemented behavior.
- Run syntax/import checks or the most relevant available tests for changed Python modules.
- For a version-only change, verify both version constants and run `git diff --check`.
- Launch the development build with `python run.py` when GUI verification is needed and dependencies are installed.
- Do not treat generated files under `build/`, `dist/`, or `Output/` as source changes.

## Windows builds

- The user primarily runs `run_profile.pyw` (and `run.py`) for local QA. For native renderer or native Qt shell changes, build and install the updated DLLs into `native/bin` (and deploy `native/bin/qt_shell/leaflet-qt.exe` via `native/build_qt_shell.bat`) before handing off or committing so `run_profile.pyw` and `run.py` immediately load the latest build. Verify that the app launched by `run_profile.pyw` / `run.py` loads those binaries without a path override. Before replacing an existing renderer build, keep the previous matching DLLs available together for local rollback.

- Run `tools/build/build_exe.bat` first. It generates icons and builds the application with PyInstaller.
- Run `tools/build/build_installer.bat` only after the executable and OCR worker outputs exist.
- Installer generation requires Inno Setup 6 at `C:\Program Files (x86)\Inno Setup 6\ISCC.exe`.
- Do not delete or overwrite existing build outputs unless the requested build workflow requires it.

## Git hygiene

- Work directly on `main`. Do not create feature branches unless the user explicitly requests one.
- Preserve unrelated local changes.
- Stage only files that belong to the requested change.
- Do not commit or push unless the user asks for it explicitly.
- Before committing, inspect the staged diff and run the relevant verification commands.

## GitHub release aliases

- After publishing a stable GitHub release, verify that GitHub marks it latest and that its uploaded Leaflet_Setup_latest.exe matches the versioned installer by SHA-256.
- Only then remove Leaflet_Setup_latest.exe from older stable releases that retain a versioned installer. Never remove a tag, release, versioned installer, source bundle, or current latest alias. Leave aliases untouched if verification fails.
- Do not build the Microsoft Store MSIX automatically during a GitHub release. Create the Store MSIX only when the user explicitly requests it, and always from the verified published tag after GitHub Actions release completion (Store is the stable channel).
