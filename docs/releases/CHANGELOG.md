# Changelog

## Unreleased (1.45.2)

### Added

- Added annotation style customization (6 preset colors + custom color picker, stroke thickness slider `0.5–12pt` for shapes/arrows/freehand ink, and opacity slider `10–100%`) in a fixed 2nd ribbon row toggled by the `✎ ▾` button on the Reader command bar (auto-expanding while drawing or selecting an annotation) and inside the **Annotation Manager** details bar. Styles persist per annotation type in `~/.spdf.json`, drive live HiDPI drawing previews, and support live in-place editing of existing annotations with Undo/Redo.

### Performance

- Added fast EPUB 2/3 cover image extraction for Home screen preview cards (reading the cover directly from the ZIP archive inside `--raster-worker` without running full-book reflow layout, with automatic page-0 render fallback when no cover image is present).

### Improved

- Enabled Home screen previews for `.hwp` (OLE2 `PrvImage`) and `.hwpx` (`Preview/PrvImage.*`) documents using fast embedded image extraction inside `--raster-worker`, keeping the crisp icon fallback when a file has no embedded preview image.
- Made Home preview resolution HiDPI-aware (`devicePixelRatioF()`, up to `640px` and scaled render factor) with a DPI-keyed PNG cache and automatic upgrade when moving to a higher-DPI monitor.
- Expanded the Windows Explorer thumbnail handler (`leaflet_pdf_thumbnail.dll`) to generate thumbnails for all supported formats (`.pdf`, `.ai`, DOS binary `.eps` TIFF previews, OLE2 `.hwp` `PrvImage`, `.hwpx` `Preview/PrvImage.*`, and `.epub` 2/3 cover images, with alpha-over-white compositing and clean fallback to per-format icons) across the installer, MSIX manifest, and `tools/windows/register_filetype.py`.

## 1.45.1 - 2027-01-02

### Added

- Added `.epub` file-type associations (installer and MSIX), dedicated EPUB document/overlay icons, Home card icon rendering, and EPUB support documentation across README, Help, and Usage Guide.
- Added an **Add annotation** dropdown button to the Reader command bar with a dedicated Fluent pen icon (`annotate`), aligned spacing and chevron indicator matching **Left Panel**, and **View → Ribbon menu** customization (reusing Highlight, Highlight + Note, Underline, Strikeout, Note, Rectangle, Arrow, Freehand ink, and Annotation Manager actions).
- Added in-document annotation click selection with a transparent-interior outline rectangle (supporting `Delete`/`Backspace` deletion, `Enter`/double-click note editing, right-click selection highlight, and `Esc`/outside-click clear).

### Performance

- Improved Home preview `CPU Worker` load balancing by keeping backlog jobs unpinned for dynamic LPT work-stealing in `RasterWorkerPool` and debouncing cache directory pruning off the worker hot path.

### Fixed

- Fixed **Presentation Mode (`F5`)** and **Full Screen (`F11`)** failing to restore cleanly by removing duplicate window-level `F5`/`F11` shortcuts, disabling/re-enabling the Win32 Aero Snap frame across fullscreen transitions, preserving normal and maximized window geometry, hiding the top info and session-restore banners during presentation, and adding **Exit presentation (Esc)** to the presentation right-click menu.
- Fixed **Windows Aero Snap** (`Win+Arrow` and edge snapping) being silently skipped on the main window due to a `(windowFlags() & Qt::Tool)` bitmask check that evaluated truthy for all `Qt::Window` instances (`Qt::WindowType_Mask`).
- Fixed sticky-note hover tooltips flickering and chasing the cursor by anchoring each tooltip once at the annotation bounding rect and hiding it cleanly on leave.
- Upgraded live **Arrow** and **Freehand ink** annotation drawing previews to HiDPI antialiased `QPainter` rendering instead of stepped rectangles.

### Removed

- Retired all unused legacy Python/PyQt5 GUI modules (64 files) and legacy PyQt5-only test suites (18 files), keeping the external `pdfeditor.app` out-of-process embedded API and `d2d_backend` compatibility module intact.
- Replaced bbox-only stale-xref annotation matching with standard PDF `/NM` unique annotation IDs so overlapping annotations edit and delete accurately, and made `edit_note` report an explicit error instead of silently succeeding when its target annotation is missing.
- Improved **EPUB** relayout reading-position preservation across theme/margin CSS changes with normalized chapter text-anchor matching (and kept strict `fz_bookmark` resolution for layout-only changes).

## 1.45.0 - 2026-12-31

### Added

- Added direct native **EPUB 2/3** reflow reading powered by MuPDF (`leaflet_mupdf_path.dll` + Qt 6 shell, with no external converter or web engine), backed by a bounded 2-slot reflow document LRU cache and automatic eviction on tab close.
- Added a compact Fluent **EPUB reflow toolbar** (`EPUB` badge, font-size `A−` / `A+` controls, margin presets `18 / 36 / 64 pt`, `Auto / Light / Sepia / Dark` themes, debounced window-width auto-reflow toggle, and **Save as PDF...**) that dynamically repaginates while preserving the reading position via `fz_bookmark` and applies MuPDF 1.28.7 per-document styling (`fz_style_document`).
- Integrated EPUB documents with the existing reader workflow: TOC navigation (`nav.xhtml` and `.ncx`), internal links, Korean/English text search, text selection and reading-order copy, persistent per-EPUB user bookmarks (`epub_bookmarks`), recent files, favorites, session restore, split view, printing, and atomic **Save As...** PDF export (`.leaflet-tmp` + `MoveFileExW`).
- Added **image replacement** (`replace_image_object`) for both existing embedded PDF images and newly placed image objects in the **PDF Editor** (**Arrange Objects** panel button and double-click on an image, preserving 8-handle resize, aspect-ratio lock, Undo/Redo, and atomic save) and **permanent blackout redaction** (`redact_rect`) with a dedicated drag mode that strips underlying text glyphs, line art, and image pixels via MuPDF `pdf_redact_page`.
- Added one-step **Highlight + Add Note...** (`Ctrl+Shift+H`, storing comments directly on `highlight`/`underline`/`strikeout` annotations in a single operation), reorganized the canvas right-click context menu with an **Add annotation** submenu (**Add note here...**, **Highlight selection + note...**, Rectangle, Arrow, Freehand ink) plus top-level **Highlight**, **Underline**, and **Strikeout** actions, and added Fluent vector icons across the entire context menu.
- Added customizable **View → Ribbon menu** toggles allowing users to show or hide individual reader command bar buttons (plus **Show ribbon menu** and **Show all (default)** reset), persisted in `hidden_ribbon_items` using dedicated `QToolButton` widgets so hiding a button never removes menu bar items or disables keyboard shortcuts.
- Added an **Add annotation** menu button directly inside **Annotation Manager** (creating notes on a chosen page via dialog, or jumping straight into **Rectangle**, **Arrow**, or **Freehand ink** drawing on the reader canvas) along with type-filter entries and localized labels for **Rectangle**, **Circle**, **Arrow / Line**, and **Freehand ink** annotations.

### Improved

- Upgraded core native dependencies for security and long-term support: **Qt `6.8.3 → 6.12.1 LTS`**, **PyMuPDF `2.1 → 2.3`** (bundled **MuPDF `1.28.6 → 1.28.7`**), **ONNX Runtime `1.31.1 → 1.32.0`**, **NumPy `2.5.4 → 2.6.0`**, and the slim **rhwp** Hangul document engine **`0.9.1 → 0.9.3`**.
- Shared `../Qt6Core.dll` with `ocr/leaflet-ocr.exe` via `/DELAYLOAD:Qt6Core.dll` (`QT_NO_VERSION_TAGGING` + Win32 preload, mirroring `../mupdfcpp64.dll`), saving ~10 MiB from the packaged app (`147.0 MiB → 137.0 MiB`).

### Fixed

- Fixed **Windows Aero Snap** (`Win+Arrow` keyboard shortcuts and screen-edge drag snapping) on the custom frameless main window by restoring `WS_THICKFRAME | WS_CAPTION | WS_SYSMENU | WS_MAXIMIZEBOX | WS_MINIMIZEBOX` with `WM_NCCALCSIZE` work-area clamping while keeping fullscreen mode borderless.
- Fixed missing English translations across recent features (**Add annotation**, **Ribbon menu**, **EPUB**, **Permanent Redact**, and **Annotation Manager**) by moving 39 plain-text entries mistakenly placed inside the `LeafletPattern` regex context into `LeafletKorean`, deduplicating repeated keys, adding 18 missing UI strings, and recompiling `leaflet_en.qm`.
- Fixed **Freehand ink** (`Ink`) and shape (`Square`, `Circle`, `Line`) annotations being omitted from **Annotation Manager**, the **Annotations** sidebar, and canvas right-click edit/delete menus (`leaflet_mupdf_path.dll` `annotTypeName()`), preserved crosshair cursor feedback, status banners, live dot/stroke preview, short-drag release vertices, optional `contents` storage, editability checks, and split-view signal wiring during annotation drawing.
- Hardened annotation editing and deletion reliability: added `annot_type` + bounding-box fallback matching when an xref is stale (returning an explicit error if nothing matches), improved canvas hit-testing (reverse stacking order, ±5 pt target padding, preferring quad hits and smaller boxes over large diagonal arrow bounds), wired `edit`/`delete` signals on split-view secondary panes, showed the annotation type in delete confirmations, and automatically dismissed the **Session Restore** banner when the user opens or switches to another document.
- Eliminated full-document white-flash flickering when adding, editing, deleting, undoing, or redoing annotations by introducing stale-while-revalidate single-page in-place refreshes (`Dx12Canvas::updateDocumentInPlace`), keeping unaffected cached pages intact and displaying the previous frame of the modified page until its updated GPU/CPU render finishes.

## 1.44.0 - 2026-12-29

### Added

- Added a Chrome-style non-blocking **Session Restore** banner at startup that asks before reopening tabs from the previous session (with a tab-list tooltip, normal vs. amber unexpected-exit styling, and automatic update-handoff bypass), plus a **Restore previous tabs on startup** selector under **Preferences → Startup & Language** (`Always ask` default, `Restore tabs automatically`, or `Don't restore`, while still prompting after unexpected exits).
- Added **Split View** (horizontal `Ctrl+\` / vertical same-document panes with lazy secondary GPU/CPU canvas lifecycle and full resource release on close) under **View → Split View**, and **Compare documents (Visual Diff)...** under **Tools** with side-by-side synchronized scrolling, crimson pixel-diff overlay mode, change percentage readout, and **Next changed page** navigation.
- Added advanced standard PDF annotations — **Underline**, **Strikeout**, **Rectangle** (`Square`), **Arrow** (`Line` with arrowhead), and **Freehand ink** (`Ink`) — with live canvas drag previews, Undo/Redo/Save/Sidecar support, a new **Annotations** sidebar panel (`View → Left Panel → Annotations`), and **Export annotation summary...** (`.md` / `.txt` with extracted markup quotes) in **Edit**, the sidebar, and **Annotation Manager**.
- Added **Save As → Save Options** AES-256 password protection & decryption (print, copy, modify, and annotate/form flags, combinable with metadata removal and Image PDF, mutually exclusive with PDF/A-2b) and **Sanitize document...** (atomic removal of metadata, hidden editing/`PieceInfo`/Illustrator data, annotations, attachments, and JavaScript using `do_clean`/`do_sanitize`) under **Tools**, preserving the original file safely.
- Added **Add Bookmark (Ctrl+B)** to the canvas right-click context menu (pre-filling the first selected line when text is selected), **Duplicate Document A** / **Top-Bottom** split / **Sync** toggle and Documents-folder default path to **Compare documents (Visual Diff)...**, and unified the **Annotation Manager** type-filter dropdown with the Fluent theme.
- Added toggleable **Real-size rulers (mm)** (`Ctrl+R`) and **Real-size grid (mm)** (`Ctrl+'`) under the **View** menu and command bar in both the Reader and PDF Editor, with adaptive tick/grid spacing, live cursor position indicator lines, active-page boundary tinting, theme-aware styling, persistent visibility (`show_rulers` / `show_grid`), and presentation-mode auto-hiding; pairs directly with per-monitor display calibration at **Actual Size (`Ctrl+1`)** for 1:1 millimeter accuracy.
- Filled in missing Fluent vector icons across Reader and Editor menus (including previously unrendered `license` and `update` icons plus new `ruler`, `grid`, `help`, `compress`, `canvas_size`, `guides`, `watermark`, and `cache` icons) and tightened the **Function Inspector** default window size from `1150 × 720` to `840 × 520` (`620 × 380` minimum).

- Added **Per-monitor display size & aspect ratio calibration** under **Preferences** (`display_calibrations` in `~/.spdf.json`): Leaflet automatically reads each connected monitor's native physical resolution, scaling factor, and EDID diagonal/aspect ratio from Windows, and lets users apply per-monitor manual diagonal/aspect overrides (including portrait-rotation handling) with a live effective PPI and **Actual Size (100%)** zoom readout.
- Added **File → Export...** reusing the **Page Organizer** visual thumbnail grid for multi-page selection (click/drag selection, select odd/even/invert/current, and range input like `1-3, 5`) with three modes: **Page Images** (`PNG`/`JPEG` with `72 / 150 / 200 / 300 / Original Resolution`, replacing **Tools → PDF → Images...**), **Text** (`.txt` / `.md` reading-order export with optional page headers), and **Extract Original Images** (lossless, deduplicated embedded JPEG/PNG extraction respecting copy permissions).
- Added **Clear cache** with live disk usage display under **Preferences → Renderer & Performance** to safely stop scene workers, delete the SQLite scene cache (including `-wal`/`-shm`/`-journal` files) and Home preview cache, and clear in-memory render and preview caches without touching documents, settings, favorites, or annotations.
- Added **Share...** to the **File** menu and the Reader command bar (with a new Fluent share icon) using the native Windows Share dialog (`DataTransferManager`), including an unsaved-annotation prompt (**Save and share** / **Share current file as-is** / **Cancel**) and a clipboard file-URL fallback if Windows Share is unavailable.

### Improved

- Upgraded **PDF Editor** object arrangement and layout dialogs:
  - Added **Artboard overview** (`Ctrl+Shift+G` in **View** and the command bar) showing lazy-rendered page cards with physical dimensions in mm (`RasterWorkerPool` generation-guarded); clicking any page jumps directly to that page on the canvas.
  - Added a **docked live HWPX editor panel** beside open HWPX tabs with live preview reload on save, `anchor_text` extraction on memos, and click-to-locate jumps from both the HWPX editor panel and **Annotation Manager**.
  - Added **PDF/A-2b standard font embedding** (`embedMissingStandardFonts` embedding Windows TrueType `/FontFile2` streams for unembedded Helvetica/Arial/Times/Courier variants), remaining unembedded-font inspection notices, and **Illustrator save-policy enforcement** (automatically detaching stale Illustrator private data via the worker when saving edits to hybrid Illustrator PDFs).
  - Added **OCR deskew inverse rotation** (`unrotateOcrItems`) so recognized text boxes on automatically deskewed scanned pages map accurately back to the original page coordinates.
  - Added 8-handle object resizing (4 corners + 4 edge midpoints), aspect-ratio locking (panel toggle and `Shift`-drag on corners), hover highlight/cursor feedback, `Shift+Arrow` 10 mm coarse nudging, and live rectangle style editing (line width, stroke color, fill toggle/color) integrated with Undo/Redo.
  - Added **Current page size** preset, independent 4-side bleed controls, and page-range targeting to **Canvas Size / Bleed**.
  - Added a live single/facing-spread preview (`BindingGuidePreviewWidget`) to **Binding / Fold Guides** and a live thumbnail margin-overlay preview (`CropPreviewWidget`) to **Crop Margins**, both with page-range targeting.
- Completed P2 Reader parity recovery:
  - Added physical monitor DPI calculation (`physicalDotsPerInch` with EDID fallback) to **Actual Size (100%)**.
  - Added secondary spread-page highlighting in two-page mode, view-rotation-aware thumbnail rendering and hit-box/viewport-marker transforms, and crimson search-hit tick marks on the thumbnail scrollbar (`SearchTickScrollBar`).
  - Added drag-and-drop bookmark reordering (`OutlineTreeWidget`), `F2` inline bookmark renaming, and automatic current-section outline selection tracking while scrolling.
  - Added asynchronous canvas annotation caching for note hover tooltips, short-click note viewing/editing, and right-click annotation edit/delete actions.
  - Added non-destructive **Temp OCR search** (`leaflet-ocr` in-memory recognition available even on read-only or PDF/A-protected scanned PDFs) and HWPX memo listing, editing, and deletion in **Annotation Manager**.
- Added **Page Organizer** file insertion from the `+` button menu (**Add from File (PDF / Image)...** / **Add Blank Page**), expanded drag-and-drop and the file picker to accept PDF and image files (PNG, JPEG, BMP, TIFF, WebP, GIF), batched consecutive images in mixed selections into exact order, removed the redundant footer **Save As...** button, and labeled the primary button **Apply** in the Editor (vs **Save (Apply)** when opened directly from the Reader).
- Replaced **Print Settings** page-range and copies spinbox arrows with Fluent `- [ value ] +` steppers matching the zoom control, and widened the settings panel to prevent text clipping.
- Enabled **File → Save As...** (`Ctrl+Shift+S`, moving **Insert signature/stamp...** to `Ctrl+Alt+S`) for unmodified PDFs (including read-only PDF/A and encrypted originals) as well as HWP/HWPX documents (removing **File → Export to PDF...**), embedded **Save Options...** directly inside the native Windows Save As dialog as a frameless downward-unfolding Fluent flyout (`IFileSaveDialog` / `IFileDialogCustomize`, removing standalone **Save Options** and **Save as PDF/A...** menu entries from Reader and Editor), removed duplicate Editor **Tools** entries (**Crop margins (numeric)**, **Edit text from list**, **Add text at coordinates**), removed **Open PDF Editor** and **New Tab** (`Ctrl+T` shortcut preserved) duplicates from **File**, removed the duplicate annotation sidecar toggle from **Edit** (kept in **Preferences**), and capped **File → Recent Files** at 10 middle-elided items (with **Show all in Home** and elided Favorites labels).
- Added global disabled styling for `QLineEdit`, `QSpinBox`, and `QComboBox`, indented the **Save Options** image resolution label and dropdown together under **Save as image PDF** so it clearly dims until enabled, and added **72 DPI** and **Original Resolution** options (preserving each page's native embedded image DPI, or `300 DPI` for vector pages) to both image-PDF saving and **PDF → Images**.
- Added author contact email (`loseless@naver.com`) and repository link to the **About Leaflet** and **Open-source licenses** dialogs.
- Unified the search panel's thumbnail filter toggle button from truncated text (`T...s`) to a 16px icon-only button (`thumbnails`) matching the previous/next buttons.
- **Worker pool load balancing, power-saver concurrency, and profiler separation**: Added idle-worker round-robin assignment, `notify_all()` wake-ups, and active-worker `EcoQoS` propagation in `RasterWorkerPool` while keeping full worker concurrency in power-saver mode (relying on Windows `EcoQoS` rather than throttling worker count). Updated `leaflet-gpu-scene-worker` (`orchestrator.rs`) to rotate idle `Pool` threads (`scene-render-0..N`) and record actual executing worker indices in `.lanes`, and separated all scene-worker profiling rows as `GPU Scene Worker` / `GPU Scene Worker #N` distinct from `CPU Worker #N`.

### Fixed

- Fixed P2 UI detail issues: removed double-percent typos (`1%%`/`100%%`/`3200%%`) in the Help dialog, restored the sidecar autosave checkbox and `1024 MB` disk cache default on Preferences reset, drew the maximized/restore caption button transparently without hover background mismatch, slimmed top frameless resize handles to avoid overlapping caption buttons, matched duplicate tabs case-insensitively on Windows, improved Home favorite star icon contrast in dark mode, routed Home right-click **Open** through the missing-file removal prompt, and normalized underscore locale tags (`en_US`/`ko_KR`) in `i18n.h` and `SettingsStore`.
- Fixed the **PDF Editor** jumping back to the top of the page after adding or editing text (or moving an object) inline on the canvas by preserving `scrollY` when remaining on the same page.

- Resolved all remaining P0 reliability, data-integrity, and responsiveness issues identified in the native Qt 6 audit (15/15 complete):
  - **Reader unsaved annotations & in-place edits**: `pageOrganizerAct_`/`fullOcrAct_` now check edit restrictions and resolve unsaved annotations before targeting `displayPath()` (with `compressPdfAct_`/`pdfToImagesAct_` also passing `displayPath()`), and `applyInPlaceEdit` writes to `displayPath_` and resynchronizes active annotation working copies/sidecars.
  - **Xref preservation across intermediate saves**: Added `preserve_xrefs` (`do_garbage=1`) across annotation, editor, and organizer working revisions plus name-based fallback in `applyFormField`, preventing broken annotation edits/deletes, undo replay, and recovery.
  - **Password-protected PDF workflow**: Fixed MuPDF `ll_pdf_needs_password()` staying set after authentication by propagating an explicit `unlocked` flag, propagated passwords across temporary copies and revisions via `PdfBridge::propagatePassword`, injected passwords in `runEditorWorkerSync`, and passed a `passwords` map for PDF merging.
  - **GUI-thread responsiveness**: Moved hover link lookup (`linksForPage`), Annotation Manager chunk loading, print page rendering (with cancelable `QEventLoop`), and `runEditorWorkerSync` waiting (`QEventLoop::ExcludeUserInputEvents` + `QTimer`) off blocking GUI calls.
  - **Embedded editor shortcut isolation**: Added `MainWindow::setReaderActionsForEditorMode` to disable reader shortcuts and `Esc` while editing (restoring focus to the embedded editor) and scoped 12 editor actions to `Qt::WidgetWithChildrenShortcut`.
  - **O(1) content isolation & OCR batching**: Replaced nested `q...Q` stream rewriting with boundary wrapping (`%leaflet-iso` single-pass guard) and batched `insertOcrText` into one overlay stream per page.
  - **Editor organizer rebase & recovery cleanup**: Removed stale `recoveryPath` when rebasing from the organizer and fixed `saveInPlace` fallback to save from `sourceCopy` when `organizerBaselineDirty` is set.
  - **Page organizer internal drag safety**: Replaced `rowsMoved` clearing with `OrganizerGridList::dropEvent` interception (`Qt::IgnoreAction`) and deferred `reorder_pages`.
  - **HWPX editing safety & reload**: Added single-pass XML unescaping, child-tag preservation, multi-paragraph memo `subList` updates, matching `fieldEnd` deletion, collision-free field/memo IDs, automatic flush of pending edits on save, and safe `nextDir` reload for HWPX documents.
  - **Rotated/cropped bleed & canvas sizing**: Mapped rotated-page bleed coordinates inversely without `cm` shifts and preserved rotation dimensions and existing `CropBox` origins in `canvas_size`.
- Resolved all 14 P1 stability, parity, and lifecycle issues identified in the native Qt 6 audit:
  - **Editor, tools, forms, signatures, and HWPX**: Fixed inverted `illustrator_compatible` save option flag and overwrite guards for PDF/A, Save Options, and Page Organizer; preserved inline text size/color/font changes, enlarged font sizes, and narrow/vertical spans (with span color inspection); batched multi-page OCR into one undoable editor operation with edit-restriction pre-checks, `shared_ptr` buffers, stderr capture, and close-time process cancellation; fixed object arrangement selection/cross-page clicking, `saveAs()` dirty/recovery preservation, `busy` re-entrancy guards, deferred multi-tab close cleanup, unsorted `duplicate_pages`, and Page Organizer unsaved close confirmation; added multiselect listbox, editable combo focus-out commit, multiline `maxLen`, and hide-before-commit to AcroForm popups plus CJK `DA` color preservation before `Tf`; cleared signature library selection when drawing or loading a new image; restored HWPX memo selection, dynamic tab counts, and unsaved close confirmation.
  - **Reader, canvas, rotation, zoom, bookmarks, and memory**: Handled `Esc` cancellation for edit overlays and note placement, stopped globally hijacking `PageUp`/`PageDown`, exited presentation mode on tab switching, and allowed opening Annotation Manager on read-only/PDF-A documents; fixed two-page primary tie snapping, exact layout-anchored `setZoom`, scrollbar drag thumbnail viewport syncing, `focusOutEvent` space-pan release, single-page wheel accumulator (`120.0`), rotation-safe snap guides, multi-line reading-order union bounds, and base-scale (`1.0`) GPU neighbor prefetch; connected `viewRotationChanged` to search hit sync, aligned red hit boxes with unrotated thumbnails, reused a single HWPX watcher, preserved pending HWPX view state, added a 48 MiB thumbnail LRU cap, removed superseded `annot_N.pdf` working copies, swapped hierarchical bookmark subtrees intact, clamped navigation history and refreshed active search on reload, and guarded the scanned OCR banner against non-editable documents.
  - **Shell, updater, settings, i18n, IPC, home, workers, and embedded mode**: Fixed `ocr/leaflet-ocr.exe` English `.qm` catalog lookup depth; unified `Software\sPDF` / `Software\Leaflet` language registry checks, `SPDF_UI_LANGUAGE` precedence in update notes, `256`/`512 MB` disk cache support and Preferences labeling, and home preview cache pruning (`200` files / `64 MiB`); guarded silent install-on-close against other running Leaflet processes and confirmed unsaved tabs before launching interactive updates; fixed multi-file/Unicode CLI parsing, empty-arg instance activation, startup-workspace AUMID timing, fragmented IPC buffering, tab-widget drag detach, and `closedTabs_` isolation; cached home favorites in memory, moved `isEncrypted` off the GUI thread, added `invalidatePreview`, and enforced embedded/read-only restrictions on Home and Tools/Recent/Favorites menus; fixed `searchThreadPool` shutdown ordering, `LEAFLET_MUPDF_DIR` override preservation in raster workers, pipe stderr draining, framing-error recovery, `.req`/`.tmp` cancellation cleanup, and unsigned LFSW payload length bounds.

## 1.43.2 - 2026-12-27

### Fixed

- Fixed a **critical stack buffer overflow crash when searching PDFs with multiple hits on a page** (sized the `hit_mark` array buffer for `fz_search_stext_page` to match the result capacity).
- Fixed a **stack overflow crash (`0xC00000FD`) caused by infinite scrollbar-toggle recursion on tall PDF pages during search/thumbnail display** (added stable width calculation, delayed layout, and a re-entrancy guard to `ThumbnailList`).
- Fixed **canvas signature/stamp placement** being ignored because overlay mode cleared before the completion event fired.
- Blocked **copy and print permission bypasses on encrypted PDFs** (text selection, word selection, reading-order copy fallback, and printing), fixed **partial output sent when canceling a print job** (calling `abort()` before `painter.end()`), fixed **`RasterWorkerPool::shutdown()` hanging on exit**, and fixed **multi-monitor `WM_DPICHANGED` HiDPI scaling being blocked**.
- Cached `PdfBridge::isEncrypted` by file metadata under a separate lock to avoid repeated disk opens and `paintEvent` lock contention/freezing during repaints.
- Fixed filtered search thumbnails appearing blank white by loading thumbnails for visible non-hidden rows and syncing item sizes.
- Fixed thumbnail selection jumping to a different page due to hidden rows when toggling the search filter, pressing `Enter` during the `180ms` debounce stepping through stale hits, and the current page number failing to update after jumping to a match in continuous scroll mode.
- Reduced the search chunk size from 4 pages to 1 page to keep clicks, scrolling, and hover responsive during searches in large multi-page PDFs.

## 1.43.1 - 2026-12-27

### Improved

- Upgraded the **Annotation Manager** into an independent modeless window with content/highlight-quote/author search, type filtering (All / Notes / Highlights / Other), a sortable 4-column table (Page, Type, Content/Quote, Author), a bottom details split pane, progressive page-by-page loading, comment editing for markup annotations (highlight, underline, strikeout, squiggly), in-window Undo/Redo/Save, a right-click context menu, and `Delete` shortcut.
- Expanded **Copy in reading order** (`Ctrl+Shift+C`) to copy the **entire current page** when nothing is selected, and upgraded multi-column ordering to a recursive XY-Cut algorithm that keeps columns properly grouped even with full-width titles and abstracts (while enforcing copy-permission restrictions on encrypted PDFs).
- Added lazy thumbnail loading, external PDF drag-and-drop insertion (with a blue insertion line including before page 1), **Duplicate selected** (`Ctrl+D`), **Reverse order**, a **Select** menu (All / Odd / Even / Invert / Clear), a right-click context menu, and keyboard shortcuts (`Delete`, `Ctrl+Z/Y`, `Ctrl+A`, `Ctrl+S`) to the **Page Organizer**.

### Fixed

- Fixed UI freezing during multi-page PDF search by opening the document once, scanning in 4-page chunks, immediately canceling prior searches on continued typing, serializing onto a single search thread, and showing progress (`Searching...`). Also restored **red match boxes** on hit-page thumbnails that jump directly to that match when clicked.

## 1.43.0 - 2026-12-27

### Added

- Added **direct PDF form (AcroForm) filling and saving**. Text fields (including Korean and multiline), checkboxes, radio buttons, dropdowns, and list boxes can be clicked and edited directly in Reader and Editor, with a form info banner and field highlight toggle.
- Added **Signature / Stamp insertion** (`Ctrl+Shift+S`, **Signature/Stamp** in the Editor command bar). Supports pen/mouse drawing, image import (automatic background transparency, sensitivity, and margin trimming), a recent signature/stamp library, opacity adjustment, live-preview click/drag placement (hold `Shift` for free aspect ratio), and one-click signing for signature fields; in the Editor it integrates with Undo/Redo and recovery records.
- Added **PDF/A detection, read-only protection, and PDF/A-2b export**. PDF/A documents (detected via XMP `pdfaid` and `/OutputIntents`) open read-only with a top info banner (**Enable Editing** button to unlock, with confirmation before entering the Editor). **File → Save as PDF/A...** in Reader, **File/Save menu → Save as PDF/A...** in Editor, and **Save as PDF/A-2b archival standard** in Save Options export a PDF/A-2b copy with an sRGB ICC output intent and uncompressed XMP metadata (encrypted PDFs are excluded per standard).

### Improved

- **Restored the GitHub updater dialog and silent background install.** Extracts only the matching language (`ko`/`en`) release notes rendered as Markdown, validates GitHub domain/file size/SHA-256 integrity, streams downloads to disk with real file size, speed (`MB/s`), and a **Release page** button, supports background downloads with silent install on last-window close (`/VERYSILENT /LEAFLETPID`) matched to install scope (`HKCU`/`HKLM`), and shows metered-connection notices with the actual file size.
- Restored **non-destructive Reader annotation sessions**, **direct HWPX body/table cell/memo editing**, **in-page Editor inline text editing (fonts, TTF/OTF, color)**, **object arrangement mode (move/delete existing PDF images, add rectangles/images, magnetic alignment guides, and mm properties panel)**, and **full bilingual Help guide and English UI translation wiring**.
- Added a **scanned PDF search OCR offer banner** and **search-result thumbnail filter**. When a textless scanned PDF returns no search hits, a Document OCR prompt banner is shown; the **Thumbnails** toggle in the search panel filters to matching pages with rotation-aware hit highlights.
- Added **live renderer switching and cache settings** (**View → Display & Rendering → Cache Settings**) applying immediately to open Reader and Editor windows while safely staying in CPU mode when GPU rendering is unavailable.
- Added **non-modifying annotation sidecar autosave** (`<file>.spdf-annotations.json`, with SHA-256 verification and automatic restore on reopen), a **Reader-to-Editor unsaved annotation handoff prompt** (Save / Discard / Cancel), and view-position-preserving reloads after saving.
- Completed **English UI catalog wiring and Korean standard dialog button translations** (e.g., Save, Cancel, Don't Save), with `SPDF_UI_LANGUAGE` environment variable override support.

### Fixed

- Fixed **cropping rotated PDF pages** (`90°`/`180°`/`270°`) in `crop_pages` so display coordinates reverse-rotate accurately to PDF `CropBox` coordinates.
- Fixed Reader reloading after Editor save so it refreshes from the original file path instead of a temporary working path and reapplies unsaved annotations so they are not lost.
- Fixed false edit rejection on PDFs with no open password that still contained an `/Encrypt` dictionary despite granting `FZ_PERMISSION_EDIT`, and passed open-password credentials to the Editor worker process when authenticated.
- Fixed truncated Editor toolbar labels and mismatched dropdown chevron sizes by unifying on the Reader's icon-only style and single `chevron_down` vector arrow, keeping the full text only on the **Back to Reader** button.
- Changed the Editor to switch in-place within the same OS window instead of launching a separate window, showed the real document filename instead of `original.pdf` in **Page Organizer** and **Document OCR**, and fixed Page Organizer card page-number overlap and its icon-only toolbar.
- Switched to **per-tab Editor management** so the top tab bar stays visible in the Editor and each tab maintains its own Reader/Editor state independently (with a 3-button close prompt: **Apply** / **Discard** / **Cancel** when closing an edited tab or exiting).
- Added **double-click on-canvas inline text editing** in the Editor so users can edit text and adjust formatting (font, size, color, background cleanup) directly on the page without a popup dialog.
- Fixed vertically stretched PDF/A protection and Edit mode banners by enforcing a slim fixed height (max `36px`), and fixed default UI language falling back to English on Korean Windows systems with no saved language setting.
- Updated edit-rejection notices to show the **owner-password encryption algorithm (e.g., `128-bit RC4`), allowed permissions, and restricted permissions** instead of a generic refusal, and alerted users immediately before entering the Editor for edit-restricted PDFs.
- **Completed full English/Korean localization**: unified UI strings across Reader, Editor, dialogs, and edit/OCR worker processes in the translation catalog, fixing untranslated Korean in English mode as well as English error messages, color pickers, standard buttons, and input context menus in Korean mode.

## 1.42.0 - 2026-12-25

### Added

- Added **direct GPU rendering for password-protected PDFs** without forcing CPU fallback. Passwords and scene data travel only over anonymous memory pipes with no `%TEMP%` plaintext files or Home preview PNG caches, and user-password documents use a Windows CNG `AES-256-GCM` (`PBKDF2-HMAC-SHA256`) encrypted SQLite disk cache for faster reopening.

### Improved

- Redesigned the PDF Editor as an independent Fluent workspace matching the Reader (icon command bar, left thumbnail/outline panel, status bar with page jump and zoom box, live dark/light theme sync, mode info banner, modeless execution, and single-window reuse per document).
- Redesigned Document OCR into a preview-based studio with real-time per-page preview, original comparison toggle, and per-page brightness/contrast adjustments (including Faint Scan and Dark Scan presets and bulk apply to selected pages).
- Improved the Editor with direct on-canvas click-to-edit and click-to-add text, live drag-to-crop dimming preview, and automatic local background-color sampling/cleanup when replacing text on scanned PDFs.

### Performance

- Added a persistent Editor worker daemon (`--daemon`), incremental edits based on the previous result, snapshot-based instant Undo/Redo, cached text-span lookup, partial thumbnail refresh for edited pages, and shared Reader scene service for noticeably faster editing.
- Replaced the PDF editing/tools backend with a standalone native executable to speed up editing, compression, merging, and splitting startup.
- Replaced the offline OCR worker with a standalone native executable for faster recognition and smaller footprint, simplifying the built-in OCR engine as the default offline path.
- Removed the PyInstaller bundle and Python/OpenCV runtimes from the distribution, reducing package size by ~71% (`464 MiB` → `135 MiB`).

## 1.41.8 - 2026-12-24

### Improved

- Added automatic detection of Windows battery saver and battery power states (preferring low-power GPUs, applying EcoQoS and lower concurrency to background workers, locking VSync, skipping next-page prefetch, relaxing scroll/zoom settle delays, and pausing Home previews when minimized). Behavior and performance on desktops and plugged-in laptops remain unchanged.
- Skipped automatic update checks and update popup dialogs on metered or tethering connections (manual **Help → Check for Updates...** remains available).
- Added Precision Touchpad two-finger smooth scrolling and pinch zoom, mouse Back/Forward history navigation, `Ctrl+Tab`/`Ctrl+Shift+Tab` tab cycling, middle-click tab closing, power-saver indicators in the diagnostics bar, and a manual-update notice on metered connections.
- Added drag-and-drop reordering and persistence for Home Favorites cards, synced with the Favorites menu.
- Added Windows 11 **Best Power Efficiency** mode detection and live 4-state power status transitions (AC/Battery × Performance/Power Saver with cause tooltips), flat vector `[ − ] [ % ] [ + ]` status-bar zoom controls without drop shadows, grayscale tab close (`×`) buttons, single most-visible-page numbering, and clearing open tabs on normal window close (preserving per-document reading positions and crash/update recovery).

### Fixed

- Fixed downward-shifted magnifying glass and clear icons inside the Find in Document input box and sidebar header alignment.

### Performance

- Reordered members and padding of the Direct2D renderer's internal `SceneCommand` struct for better memory layout efficiency.

## 1.41.7 - 2026-12-24

### Improved

- Removed full-path hover tooltips from Home screen Favorites and Recent Files thumbnail cards.

### Fixed

- Fixed partial blank areas temporarily appearing when panning or zooming out after zooming in (adjusted background sharp-atlas request timing, partial overlay ordering, full-page base scene retention, and larger pan margins).

## 1.41.6 - 2026-12-23

### Added

- Restored automatic persistence and reload of open tabs, active tab, window geometry, and per-document last read page, zoom, scroll position, rotation, and two-page view; Reopen Closed Tab (`Ctrl+Shift+T`) also restores the last view state.
- Opening documents from File Explorer now adds a tab to the existing Leaflet window; added **File → New Window (`Ctrl+Shift+N`)**, **Move Tab to New Window** from the tab context menu, and dragging tabs outside the bar to tear them off.
- Added password prompt support for opening password-protected PDF documents.
- Restored `.ai` and `.eps` file opening and multi-file selection in **Open File**.
- Added **Open Source Licenses...**, **Check for Updates...**, and a scrollable detailed user guide (`F1`) under **Help**, and restored **Default PDF App / Browser Settings...** under **Preferences** (standalone builds check for updates automatically every 24 hours).
- Added internal PDF page links and external web/mailto links (`Ctrl+Click` or Hand tool), double-click word selection, and multi-column **Copy in reading order (`Ctrl+Shift+C`)**.
- Added in-reader **Highlight selection (`Ctrl+H`)**, **Add note (`Ctrl+M`)**, **Annotation Manager (`Ctrl+Shift+M`)**, and **Bookmark editing** (`Ctrl+B` to add; right-click rename, delete, reorder, and TXT import).
- Added **Page Organizer (`Ctrl+Shift+P`, Fluent UI with multi-PDF merge and range split)**, **Document OCR (`Ctrl+Shift+R`, progress, cancel, and engine choice)**, **Compress PDF**, **PDF → Images**, **Images → PDF**, and **Save Options / Image PDF** under **Tools**.
- Added **Save (`Ctrl+S`)**, **Crop Margins**, **Canvas Size / Bleed**, **Binding / Fold Guides**, **Watermark**, **text editing with font size**, and **crash recovery for unsaved edits** in the PDF Editor.
- Added **File → Export as PDF...** and automatic reload on source file change for HWP/HWPX viewing.

### Fixed

- Embedded the app icon and version resources into the executable and resolved icon/license paths under `_internal/assets`, fixing the default icon appearing on the taskbar and Alt+Tab.
- Removed internal technical phrasing from the window title, Home version label, and About dialog to show clean product name and version only.
- Wired Home preview and GPU scene disk cache persistence and reuse.
- Fixed clipped/corrupted scenes and shifted window state, zoom, or scroll position when entering and exiting Presentation mode (`F5`) on high-resolution posters/documents.

### Improved

- Restored Recent Files menu (up to 30 items with parent folder display and clear list), Favorites menu (add/remove current file), tab context menu (print, close tabs to the right, move to new window), `Alt+Wheel` 1% fine zoom, missing-file removal prompt on Home, and hiding Home history in embedded mode.
- Significantly reduced installer size by excluding unused `dxcompiler.dll`/`dxil.dll`, unused layout ONNX models, and duplicate packages (`_path_packer`, Editor-side `numpy`).
- Added UI language setting (Korean/English), Firefox PDF default-viewer policy toggle, left-panel **Page Number List**, **Copy Render Diagnostics**, and improved cross-monitor DPI transitions (`WM_DPICHANGED`).
- Reorganized **View** into submenus (**Zoom**, **Navigation**, **Page Layout & Rotation**, **Mouse Tools**, **Display & Rendering**), added a **Display Color** menu icon, removed duplicate **Preferences** from **Help**, and added clickable favorite stars on Home cards.
- Fixed missing page numbers in the GPU scene disk cache key for multi-page PDFs.

## 1.41.5 - 2026-12-21

### Added

- Added Display Color settings to the Qt 6 View menu (default follows the document, with manual CMYK and RGB overrides).
- Added PDF page management, text editing, notes, bookmarks, watermarks, current-page OCR, and Save As in Qt 6, with Undo/Redo operating from a copy of the original document.
- Ran the development Function Inspector as a separate Qt 6 process updating every 0.5 seconds, with live/cumulative module call trees, per-function stats, timeline, and memory usage; external `AppWindow` integration launches a standalone Qt 6 window and is incompatible with legacy widget embedding.
- Added read-only viewing for legacy binary **Hangul (`.hwp`, HWP 5.x)** documents via the bundled `rhwp.exe` engine across both the Native Qt 6 GPU reader shell and the PyQt5 shell (reading, search, copy, print, and PDF export without modifying the source `.hwp`).

### Performance

- Restored the **multi-process CPU raster worker pool (`--raster-worker`, default 2–4 workers)** with independent `mupdfcpp64.dll` contexts in the Native Qt 6 reader shell to remove the single-mutex serialization bottleneck, and re-enabled parallel GPU scene transfer/preparation workers (`--transfer-workers 2`). Function Inspector shows per-worker modules and timeline lanes (e.g., `CPU Worker #0`, `CPU Worker #1`).
- Split single-page CPU rasterization and crisp-zoom rendering into 4 horizontal bands across workers, reused Home previews and CPU renders as the sidebar page-1 thumbnail to avoid duplicate page-1 rendering, and scheduled the Home preview queue largest-first (LPT).
- Removed unnecessary initial CPU raster requests running alongside scene preparation in GPU mode (now triggered only on GPU failure/fallback).

### Fixed

- Matched sidebar thumbnail item spacing (`4px`) and internal padding in the Native Qt 6 reader shell to the previous design.
- Fixed a stale GPU session lock remaining after Leaflet closed during installation, updates, or Windows session shutdown, which previously caused false GPU rendering failure notices on the next launch.

## 1.41.4 - 2026-12-17

### Added

- Added **Save as Image PDF (non-editable)** to Save Options in **Save As**, with 150/200/300 DPI choices to export all pages as flat image PDFs while keeping the open editable document intact when saving to a new file.
- Added **Preferences (`Ctrl+,`)**, **Continuous scroll / Single-page view switching** (`View → Page Display` and ribbon toggle), **Integrated Print Preview with Overprint preview (`Ctrl+P`)**, **direct PDF Editor switching (`Ctrl+E` / Home "Open Editor")**, status-bar **direct page jump (`Ctrl+G`)**, and background headless smoke-launch support to the Native Qt 6 GPU reader shell.

### Fixed

- Raised DX12 GPU scene import limits for path segments (`524,288`) and page image memory (`64 MiB`) with automatic splitting of oversized solid fills, and added partial viewport recompilation (`--viewport`) for crisp high-zoom rendering.
- Fixed GPU scene import, CPU fallback, and zoom rendering issues in the Native Qt 6 GPU shell (`native/qt_shell`):
  - Supported the 64-byte `LFSW` header offset (`Invalid LFDC header`) and `LFZ1` chunk / LZ4-compressed image imports (`spdf_d2d_import_packed_rust_scene`) in the GPU scene worker parser, showing exact HRESULT / DX12 unsupported reasons on failure.
  - Applied color/CMYK environment settings (`LEAFLET_DX12_COLOR_IMPORT`, `LEAFLET_DX12_CMYK`, `LEAFLET_CMYK_PAGE`) and 65×65×65 3D LUT upload (`spdf_d2d_set_luminosity_lut`) so CMYK/ICC color-managed PDFs and Luminosity soft masks import directly into DX12 GPU scenes.
  - Synced tab title badges (`CPU` / `CPU+GPU`) with the actual rendering path whenever a page falls back to CPU or visible pages include CPU fallback.
  - Upgraded CPU rendering and CPU fallback zoom rendering to re-render only the visible viewport up to 3200% via `leaflet_pdf_render_clip_bgra` instead of staying on a low-resolution full-page bitmap.
  - Immediately released DX12 surfaces and pending work per generation for hidden tabs during rapid tab switching to stop freezes, and restored the blue viewport indicator box on the left thumbnail panel (supporting click/drag navigation).
- Fixed 3200% zooming on high-resolution displays triggering CPU fallback due to the DX12 scale limit, and forced a relayout when falling back from GPU to CPU so zoom results display properly.
- Fixed DX12 line inspection on PDFs with large internal coordinates to transform lines into page coordinates first.
- Fixed `QPrinter::pageRect` margin offsets being double-applied to the `QPainter` origin during print preview and actual printing, which shifted pages toward the bottom right.

### Improved

- Switched the HWPX preview engine (`rhwp.exe`) to a slim build excluding unused `native-skia` and `pdf-import` features (`74.2 MB → 20.5 MB`), and excluded unused PyQt5 modules, plugins, and debug symbols (`.pdb`) from the installer to save distribution space.
- Added the Native C++ Qt 6 + DirectX 12 GPU reader shell (`native/qt_shell`) without PyQt or a Python UI layer and wired it as the default launcher (`run.py`, `run.pyw`, `run_profile.pyw`, `--native-qt`; `--pyqt` switches back to the legacy UI).
  - Matches the legacy PyQt5 reader UI/UX: frameless window with unified caption tab bar (`WindowChrome`), menu bar (`File`, `Edit`, `View`, `Help`), compact ribbon toolbar (dark mode toggle, rotate left/right, Find, Favorites, left-panel dropdown, zoom, fit width, fit page, two-page view, presentation, fullscreen), fit-width tightly spaced thumbnail panel with sidebar header and search panel (Page Previews, Bookmarks, Find in Document), Home screen (`~/.spdf.json` first-page preview cards, generous card spacing, recent files, favorites), high-DPI pure-vector Fluent icons, 4 light/dark themes (with or without documents), zoom spinbox (`25%`–`3200%`) and rendering diagnostics (path and fallback-reason tooltips) in the status bar, automatic initial fit-width, unified shortcuts (`Ctrl+O/F/W/C/A/=/−/0/9/1`, `Ctrl+[/]`, `F3/F5/F11`, `PgUp/PgDown`), GPU document night mode, and HWPX preview (`rhwp.exe`).
- Added a Qt Quick reading mode (`--qt`) to the dev launcher to open PDFs, navigate pages, and zoom without PyQt.

### Performance

- Reused private copies of unchanged PDFs in the vector worker, keeping the previous view visible while zooming the same page until the new view is ready.
- Moved final DX12 command submission, presentation, and GPU completion waits to a dedicated thread, coalescing queued repaint requests into one.
- Temporarily paused thumbnail and nearby-page prefetching while zooming, prioritizing visible tiles and refinement work first.
- Moved last reading position and update recovery writes out of process, reducing redundant position saves and Home refreshes when closing the last tab.
- Deferred PDF engine and Editor loading when opening an empty window, and loaded HWPX and OCR modules only when used.

### Other

- Added an experimental `--adaptive-lod` option to the dev launcher to skip drawing small rectangles in DX12 while panning and restore full detail when stopped (off by default).

## 1.41.3 - 2026-12-14

### Improvements and fixes

- Fixed a DirectX 12 rendering failure on pages containing patterned Type 3 glyphs.
- Reused repeated glyph outlines to speed up page preparation.
- Documents with repeated GPU rendering failures now switch to CPU rendering.
- Improved parallel processing while zoomed in and color compositing for CMYK pages.
- CPU workers now stay available across documents. The sidebar and page organizer prioritize visible thumbnails and share them when disk caching is available.
- Corrected GPU compositor and tile labels and renamed the shared PDF raster worker.

## 1.41.2 - 2026-12-13

### Fixed

- Fixed Qt 6 recognizing reading/edit mode requested by installer shortcuts.
- Fixed OCR misinterpreting wide word spaces within a line as two columns, duplicating text or dropping the bottom of two-column documents.

- Fixed a crash during GPU refinement when zooming into complex PDFs.
- Added transparent taskbar icons for light and dark themes in the Store package.
- Fixed a crash when opening or scrolling certain PDFs with GPU rendering.

## 1.41.1 - 2026-12-10

### Improved

- Probe optional DirectStorage support on startup and restore cached GPU vectors and sharp tiles directly to GPU resources when available.
- Run reader page layout, pointer mapping, zoom animation, and visible tile planning in Rust.
- Run the reader view and nearby-page prefetcher in Rust, including backend selection, worker scheduling, and CPU and GPU frame composition. Keep the existing reader import for integrations and show named Rust entry points in the development function inspector.
- Move the GPU surface, scene, and bitmap C ABI bindings (`GpuSurface`, `GpuScene`, `GpuBitmap`) into Rust FFI (`_path_packer`) and isolate `d2d_backend.py` as a lazy fallback and compatibility module.
- Present DX12-capable displays directly through a native DX12 SwapChain compositor (`IDXGISwapChain3`, batched `CopyTextureRegion` sharp atlases, solid/texture quad shaders, 3D night-mode LUT shader, and direct DX12 scene rendering) backed by a unified D3D12 device with dedicated Graphics, Compute, and Copy queues, unified VRAM budgeting, and a GPU-fence-synchronized zero-copy tile pool without `D3D11On12`. Keep the standalone Direct2D path for non-DX12 GPUs and fallback helpers, and report the active backend in renderer diagnostics.
- Complete the native DX12 compute pipeline with two-pass compact atomic binning, page-resident GPU scene reuse, spatial cell grids with analytic antialiasing, strokes, hairlines (including dashed hairlines), rotated/affine views, gradient meshes, patterns, premultiplied/backdrop bitmaps, non-separable blend modes (12..15), opacity groups, alpha masks, Luminosity 3D LUT soft masks, and backdrop-recovery blend groups (`COVERAGE`), while skipping upfront D2D COM resource creation on DX12 hardware.
- Replace the `Reader`/`Edit` tab prefix with the PDF's detected native color space and renderer badge by default (`[RGB/GPU]`, `[CMYK/GPU]`), with configurable `Tab status label` choices in View and Preferences.

### Fixed

- Show module, function and timeline views inside the existing live and cumulative profiler tabs, including elapsed time for pending and completed sharp rendering.
- Keep the selected profiler sort column and direction when new measurements arrive.
- Reorganize the development profiler around logical pipeline modules (`Parser`, `CPU Orchestrator`, `CPU Worker #0/#1…`, `GPU Upload`, `GPU Worker`, `Present`, `Editor`, `UI / App`) with rolled-up tree call/duration/share columns, adaptive units (`ns`/`µs`/`ms`/`s`), and CPU, FFI, worker, and DX12 GPU timelines.
- Allow startup when Windows denies access to the reader/editor communication pipe.
- Show GPU preparation status without reporting a CPU preview while the GPU scene is loading.
- Honor the development launcher's DX12 preference for supported sharp tiles and experimental paint. Enable it automatically in the profiling QA launcher.
- Reuse compiled GPU scenes across zoom changes and upload large viewport resources on the background worker to reduce stalls on complex illustrations.
- Report DX12 activity from the direct DX12 scene draw path and GPU backend probe so the status bar shows `DX12` instead of `D2D` and the renderer menu shows `GPU (DirectX 12)`.
- Expose internal native scene worker lanes (`CPU Worker #0..#3` scene preparation and path bounds) in the development profiler without double-counting.
- Fix D3D12 graphics/copy queue synchronization and in-flight tile/atlas lifetime hazards that caused `DXGI_ERROR_DEVICE_REMOVED` freezes during repeated zoom.

### Performance

- Reuse sharp GPU tiles when returning to the same zoom and location within the reader's retention budget.
- Use one application-wide Qt event filter for translation, title bars, and reader input across all windows.
- Skip repeated toolbar translation when Qt creates animations during reader zoom.
- Schedule visible GPU tiles by estimated replay cost, keep the first visible tile responsive, and reuse gradient resources across tiles.
- Publish prepared scenes before saving them to the scratch cache, and give costly scenes more time in the disk and GPU caches.
- Shorten sharp and vector worker polling intervals (`8 ms` / `10 ms`), use `1024px` sharp tiles on pure DX12 pages, and batch up to 4 pure DX12 tiles per compute/copy submission (`leaflet_dx12_page_render_batch_affine`).
- Pre-warm default and per-page ICC color links across all zoom scales before parallel worker lanes start and enlarge vector task batches, eliminating `fz_icc_link` store contention and multi-lane compile slowdowns on dense CMYK/vector PDFs.
- Parallelize CPU tile rasterization (`ReaderRaster`) across up to 4 worker processes (`CPU Worker #0..#3`) instead of serializing one tile at a time on `CPU Worker #0`.

## 1.41.0 - 2026-12-07

### Added

- Add an overprint tab to print preview and an RGB or CMYK proof setting for the CPU renderer.

### Improved

- Click Leaflet next to the tabs to go home while keeping documents open.
- Use distinct thumbnail badge colors for PDF, AI, EPS, and HWPX in Windows Explorer.
- Keep previously generated thumbnails ready to use when scrolling back.
- Mark pages containing matches in yellow on the search thumbnail scrollbar. Offer OCR search when a PDF has no searchable text.
- Start new disk caches at 1 GiB and index the cache schema and eviction order.

### Performance

- Plan nearby page prefetch in Rust and size the background worker pool by CPU availability and RAM.
- Skip distant strokes and glyphs before compiling the high-zoom region.
- Pick the number of GPU scene preparation workers from the work estimated for the first view or the zoomed area.
- Save the worker limit on first launch so subsequent sessions reuse the same ceiling.
- Bypass the document render disk cache when running Leaflet from source.

### Fixed

- Restore the renderer and cache options in the Microsoft Store build.

### Other

- Show the shortest and longest calls in the development function inspector.

## 1.40.4 - 2026-12-05

### Improved

- Label the RAM and disk cache settings by storage type in the renderer menu.
- Turn off the optional CPU preview before the first GPU frame by default.

### Performance

- When panning at the same zoom, render a newly exposed strip in one pass when it fits within the GPU tile budget, reducing repeated blending.
- Let GPU work for newly visible areas take priority over preparing the area outside the screen.

### Other

- The development function inspector shows one-second samples and cumulative timings on separate tabs.
- The development function inspector shows the current RAM and GPU memory usage of the Leaflet process.

## 1.40.3 - 2026-12-05

### Improved

- Keep file history and reading positions private to the standalone app. The thumbnail panel scrolls with the mouse wheel and has no visible scrollbar.
- PDF thumbnails show a red Leaflet badge. GPU zoom prioritizes visible tiles and applies completed work while panning.
- Open search with Ctrl+F or from the ribbon’s Left Panel menu. Matching page thumbnails show red outlines around the results.

### Performance

- Panning at the same zoom reuses sharp overlapping GPU pixels while newly exposed areas fill in.
- Render search thumbnails at a smaller size and reuse the same CPU worker for the document.
- Reuse GPU scenes from the scratch disk when reopening unchanged PDFs in the reader.
- Prepare a sharper first-page preview off the reader thread and reuse it from the scratch disk.
- Check for an existing text layer in the reader only when OCR runs.
- Render PDF previews and CPU tiles in background workers to keep the interface responsive.
- Prepare GPU tiles at the target zoom level while complex PDFs are still animating.
- Keep the PDF viewport size stable during zoom by reserving space for both scrollbars.
- Display lightweight PDF pages directly on the GPU and use a CPU preview when preparation takes longer.

## 1.40.2 - 2026-12-03

### Performance

- Check for unsaved recovery copies only in the editor to reduce reader startup delays.
- Render sidebar thumbnails for unchanged PDFs in a background process so they do not interrupt scrolling or zooming.
- Reduce repeated work in Windows input and avoid rescanning already translated child widgets when panels are shown again.
- Defer speculative GPU cache maintenance until the visible page is ready.
- Start preparing higher-resolution images for the visible area as soon as zoom settles. When panning at the same zoom, copy overlapping areas of the previous GPU frame in larger blocks.
- Reduce GPU preparation time for grouped artwork by preparing fill geometry only for paths drawn with a solid fill.

### Improved

- Show PDF thumbnails on the Windows desktop and in File Explorer, with a small Leaflet icon in the lower-right corner.
- Let Windows 11 choose from multiple sizes for Store document icons, including the original 256×256 images.

### Fixed

- Keep the renderer status current after switching back to GPU rendering following zoom or panning.

## 1.40.1 - 2026-12-02

### Added

- Open HWPX documents in the standard Reader view and save body or table-cell text changes in Editor mode.
- Report pages that could not be rendered on the GPU from the renderer menu.

### Improved

- Use larger Store file-association icons for clearer PDF, AI, EPS and HWPX icons on high-DPI screens.
- Open Annotation Manager automatically for HWPX files containing memos. Edit existing memos or add a memo to selected text in Reader and Editor modes.
- Show a short progress message and a small spinner at the bottom left when opening a document or preparing a newly selected page for GPU rendering.
- Keep the rendering label stable when switching away from a PDF tab.

### Performance

- Save changes to existing HWPX memo text without rebuilding the document preview.
- Keep text and lines sharp while zooming PDFs with GPU rendering, using direct vector drawing on larger pages when recent frames show enough headroom.
- Keep the last GPU frame visible while preparing a new zoom level for PDFs with complex transparency.
- Keep pages on the GPU during zoom and pan after their first GPU frame.
- Reduced GPU copying when zooming in on complex PDFs by reusing the same background for curved edges and transparency masks.
- Draw eligible transparency groups directly on the GPU to reduce repeat drawing when zooming complex PDFs.
- Prepare zoomed pages with complex transparency faster by reducing temporary GPU copies.
- Apply curved clip boundaries directly on the GPU during zoom updates, reducing temporary surfaces.

### Fixed

- Locate HWPX memos attached to empty table cells or repeated text.
- Preserve stored line layout for HWPX text when adding memos and show memo pages and attached text in Annotation Manager.
- Fixed white blocks around transparent artwork when zooming in closely on some PDFs.
- Fixed two small windows flashing before the home screen appeared.

## 1.39.6 - 2026-11-30

### Improved

- Remove the reader system tray option so the app exits when its last window closes.

### Performance

- Display zoomed illustrations with overlapping transparency effects faster while preserving their edge colors.

## 1.39.5 - 2026-11-30

### Fixed

- Keep dense transparency groups on the GPU instead of rasterizing them on the CPU.

- Keep the GPU preview during wide zoom changes and switch to a complete sharp frame to prevent flashes of white or purple in some PDFs with transparency.

### Performance

- Add opt-in early GPU uploads and geometry group preparation, overlapping resource creation with scene preparation.

- Prepare the default CMYK color conversion while collecting the first page, and warm document-specific transforms before eligible parallel composition.

- Share normalized drawing records and index preceding paint state once per page to reduce GPU preparation work.

- Allow large mixed vector/image pages to prepare independent objects in up to four lanes while limiting retained-record duplication.

- Reuse a shared Rust renderer pool across pages, continuously dispatch object preparation, overlap ordered scene import, and transfer native buffers without copying.

- Share captured page resources between Rust preparation workers and coordinate nearby-page CPU and temporary-memory reservations.

- Show the first preview sooner on large pages and prepare nearby pages while processing paths on the visible page.
- Reduce image and mask pixel copies when preparing GPU scenes.
- Release image buffers earlier to reduce memory use while preparing GPU scenes.
- Compress prepared images and masks, then unpack them as needed for GPU upload to reduce memory use.

## 1.39.3 - 2026-11-20

### Improved

- Click the left panel title to switch between page thumbnails and a compact page list.

### Performance

- Reuse a finished GPU view when returning to a recent zoomed area, preventing a color shift from a temporary CPU frame.
- Keep previously viewed zoomed areas in compressed memory so revisiting them can reuse the prepared drawing data.
- Use less memory during zooming by preparing nearby pages at a lower resolution and releasing temporary GPU tile copies once the page is ready.
- Update the viewport once per zoom step or diagonal scroll input so the reader prepares only the final position.
- Keep zoom and scrolling responsive by reusing prepared previews and applying new GPU scenes after input pauses.
- Avoid preparing another GPU scene when the completed region already covers the screen. Skip sharpening regions left behind after a pan.
- On GPU-supported pages, reuse available GPU previews and display the sharp GPU tiles as they arrive, avoiding an intermediate CPU rendering pass.
- Reduce GPU memory use in gradient-heavy PDFs by sharing identical gradient colors and positions. Gradients with matching geometry can also share a brush.
- Keep useful GPU refinement running while scrolling and display completed tiles at their new positions to reduce blurry updates in complex documents.
- Prepare a wider margin around zoomed viewports and refresh it before scrolling exposes a gap. Reuse partially covered tiles and redraw only newly exposed strips, retaining the existing GPU cache memory limit.

### Fixed

- Fix clipped highlights and rings in PDFs that extend radial gradients past their outer edge.
- Preserve the original transparency color space when preparing pages for GPU rendering.
- Use GPU RGB blending for a consistent appearance in supported CMYK transparency effects while zooming.

## 1.39.2 - 2026-11-17

### Improved

- Show first-page PDF preview cards on the home screen, with columns adapting to window width. Stack Favorites and Recent in one scroll area; show up to two favorite rows (one on short windows) with an expansion button. Keep the latest 30 recent files.
- Reuse home thumbnails across launches within the shared disk-cache budget. Scene-cache Off still retains up to 16 MB of thumbnails. Remove thumbnails when files leave both Recent and Favorites; prepare visible previews outside the GUI process with bounded RAM.
- Label GPU scenes containing ordinary images or masks as GPU rendering. Reserve CPU+GPU rendering for actual CPU-rasterized regions, and clarify GPU image drawing, color conversion, and mask composition in the responsibility tooltip.

### Performance

- Restore saved home thumbnails together without launching the PDF engine, reducing delayed, sequential card updates after restarting.
- Use GPU preparation for supported ICC/CMYK image color conversion and alpha masks. Render independent vector patterns with a retained GPU pattern instead of duplicating cell commands. Keep bounded decoding and regional fallbacks.
- Keep eligible JPEG images, including small previews, compressed through page preparation and caching, and use GPU-assisted YCbCr display. Reuse native-resolution scenes across zoom levels without preparing them again.
- Prepare up to four nearby vector pages concurrently with short-lived native workers. Cache completed scenes in RAM, prioritize the visible page, and limit ongoing work by available memory.

### Other

- Add `run_cpu.py` for local comparisons. Open a fresh Reader process using CPU rendering without changing saved renderer preferences or joining the resident tray process.

## 1.39.1 - 2026-11-08

### Improved

- Increase recent-file history from 10 to 50 entries on the home screen and in the Recent Files menu.

### Performance

- Plan mask backdrop inputs only at scope closure, avoiding simultaneous reservation across nested masks and reducing unused temporary GPU storage.
- Reduce repeated GPU preparation and transparency-effect setup while zooming and panning complex pages. Skip larger off-screen vector ranges during sharp rendering. Release idle pixel buffers and scene resources when no longer needed.

## 1.39.0 - 2026-11-06

### Added

- Offer include/exclude document choices directly under View → Dark mode. Document colors follow the app theme and the ribbon moon remembers inclusion. Darken bright paper and lighten text while preserving pictures and already-dark areas when possible, without changing the PDF file.

### Improved

- Prepare nearby vector pages according to scene sizes and available memory, without fixed page-count limits. Keep recent scenes ready and archive displaced scenes with background LZ4 compression in RAM, restoring them without disk access or PDF recompilation. Clear stale scenes on edits, close and memory pressure.
- Right-click the moon to choose document inclusion. Remove accidental command-bar hiding from the default context menu; toggle the command bar with its checkbox in View.
- Add an icon-only Dark mode button to the reader and editor ribbon. Switch immediately between light, dark and Windows appearance, and remember the choice.
- Put the editor's magic wand on the reader ribbon and remove its back/forward navigation buttons.
- Keep custom title bars, document tabs and window controls readable in light and dark mode.
- Switch between Reader and Editor from the home screen; close the empty previous home only after the other workspace is ready.
- Center the ribbon moon without a split arrow and move appearance options to View → Dark mode, with menu labels shown in full on the home screen and in documents.

## 1.38.0 - 2026-11-05

### Added

- Copy selected text or the current page in AI-assisted reading order (Ctrl+Shift+C). Analysis runs locally and releases its model memory when finished.

### Improved

- Switch CPU/GPU display immediately from the View menu, preserving the current document, zoom, reading position and unsaved changes.
- Add display renderer selection and a vector page cache limit to the View menu. Retain recently viewed GPU drawing resources and prepare nearby pages without creating page-image caches.
- Show Reader or Editor mode clearly on the home screen.
- Reduce redundant opacity composition for single gradients in complex illustrations.
- Reduce blur after zooming complex posters by preparing sharp GPU tiles immediately. Keep small knockout illustrations on the GPU when their command count is low.
- Allow larger GPU pages with a higher, bounded memory budget. Prevent unusually complex glyphs, deeply nested patterns, empty gradients and very wide images from unnecessarily switching the entire page to CPU display.
- Draw more transparency, patterned fills, mesh gradients, Type3 glyphs and dashed hairlines on the GPU, reducing CPU bitmap preparation while zooming. CMYK transparency uses an RGB approximation; CPU mode retains the reference appearance.
- Follow Windows light/dark mode for the interface, title bars and icons while keeping PDF colors unchanged.
- Use Leaflet consistently in documentation titles and product guidance while retaining internal compatibility identifiers.
- Keep the editor entry in the Edit menu and Ctrl+E shortcut, simplifying the reader toolbar.

- Render simple Type3 vector fonts directly on the GPU, keeping text sharper while zooming and reducing high-zoom memory use.

- Reduce installation size by excluding an unused software graphics library.

- Reduce OCR package size by rendering PDF pages in an isolated helper using the main application runtime.

- Update the PDF engine, image processing, OCR and packaging libraries.

### Fixed

- Avoid rendering complex illustrations twice after zooming while higher-resolution images are still being prepared.
- Fix release packaging tests on Windows accounts with short temporary-directory paths.
- Include exact-version source directions for the PDF engine's compatibility packages when preparing release files.
- Keep Reader and Editor shortcuts distinct in the Windows Start menu. Create desktop shortcuts as a pair and provide separate Reader/Editor entry points in Store packages.
- Fix installed OCR failing to initialize because of an outdated bundled runtime.
- Preserve required Python SSL runtime data so installed OCR can download its models.

## 1.37.5 - 2026-11-03

### Improved

- Simplify the rendering status tooltip to show only the work handled by the CPU and GPU.

### Other

- Organize repository tools and detailed documentation by purpose, and simplify the English and Korean landing pages.

## 1.37.4 - 2026-11-02

### Improved

- Raise the document zoom limit to 3200%, including percentage input and saved reading positions, while keeping high-zoom rendering memory bounded.

### Performance

- Keep the document view responsive while receiving prepared GPU pages, and reduce temporary pixel memory when displaying CPU-rendered tiles.

### Fixed

- Fix two-finger touchpad scrolling losing diagonal movement in document and artboard views, and prevent diagonal movement at page edges from turning pages unexpectedly.

## 1.37.3 - 2026-11-01

### Performance

- Prepare complex PDF pages faster when opening documents and switching pages.
- Reduce memory use when viewing PDFs, including page previews and thumbnails.
- Reduce waiting when returning to previously opened PDFs.

Some illustrations may show slight differences in colors or edges. Use CPU mode when you need to check the exact appearance.

### Fixed

- Fix GPU-rendered pages containing ordinary images being incorrectly labeled CPU+GPU.
- Fix GPU display falling back to CPU when a development launch uses another Python environment's PDF libraries.
- Preserve the reason for switching to CPU display when GPU preparation fails.
- Make development launches through `run.pyw` open a fresh process and exit on close without reusing or remaining in the system tray.

## 1.37.2 - 2026-10-28

### Improved

- Use a dedicated left-sidebar icon for the panel button so its purpose stays clear, including when the panel is hidden.

## 1.37.1 - 2026-10-26

### Improved

- Pan the reader and editor document views horizontally and vertically by holding the middle mouse button and dragging, while keeping the selected tool and existing selection.
- Exclude files in temporary folders, including Outlook attachment caches, from Recent Files and filter existing temporary entries from the home page and menu.
- Name the main Start menu and desktop shortcuts simply Leaflet.

### Performance

- Keep high-zoom GPU image storage bounded by preparing only the visible image regions and up to one screen of margin on each side. Text and paths remain vector; approaching the prepared boundary starts replacement early, with a bounded area on large displays.
- Release intermediate color/mask images as each alpha scope is combined during extraction, lowering preparation memory and keeping more source densities within the existing GPU image budget.
- Fold compatible raster alpha masks into their color images, reducing GPU composition and image storage. Keep sharp masks with different sampling rules separate; filtered edges may differ slightly.
- Reduce UI preparation work and duplicate scene storage during exact GPU updates.
- Prepare worker resources only for commands selected by visible tiles, reducing unnecessary preparation on zoomed pages.
- Plan temporary GPU surface lifetimes per tile and allocate bounded texture-array storage in batches, reducing repeated allocation during exact composition.
- Compile small, complex isolated illustrations into bounded transparent images before expanding their geometry, reducing GPU scene preparation and drawing work. Keep surrounding text and clipping as vectors; illustration colors and edges may differ from CPU mode.

## 1.37.0 - 2026-10-21

### Added

- Manage document annotations in a separate window: search notes, highlighted text and authors, filter by type, navigate to their locations, edit comments and delete annotations. Keep saving and undo/redo connected to the original document.
- Add magnetic image/object placement against page and peer edges/centers, with visible alignment guides and a toolbar/property toggle. Hold Ctrl to move freely while retaining guides; keep Shift axis locking and single-step undo.

### Performance

- Improve GPU rendering of complex PDF pages by reducing intermediate transparency, clipping and mask composition work. Keep text and vectors at full display resolution; antialiased effect edges may differ slightly.
- Reduce GPU scene preparation overhead and memory use on complex pages.

### Improved

- Close the left thumbnail/bookmark panel directly with its header's X button.

## 1.36.0 - 2026-10-15

### Added

- Add an editor artboard overview with multiple PDF pages on one canvas, zooming, panning and view-only page arrangement. Double-click a page to return to precise editing; keep PDF coordinates and page order unchanged.

### Improved

- Enable highlights and notes in reader mode, with Save writing them into the original PDF and Save As creating a PDF copy. Preserve annotation undo/redo and prompt before closing or switching to the editor with unsaved changes.

### Fixed

- Add an Illustrator-compatible PDF save checkbox, enabled by default, to remove outdated Illustrator editing data and prevent old pages or content from returning. Uncheck it to preserve existing Illustrator data; original AI layer/effect editing is not reproduced.

## 1.35.1 - 2026-10-09

### Performance

- Improve zoom responsiveness on complex GPU-rendered pages and progressively restore sharp detail after zooming stops.
- Reuse rendered results across zoom levels and pans, adjusting the GPU cache to available memory to reduce repeated rendering.

### Other

- Recommend Microsoft Store for the stable version in both READMEs.

## 1.35.0 - 2026-10-08

### Improved

- Choose whether to remove document metadata and Leaflet object re-editing information when saving as PDF. Both options are off by default and preserve visible content.
- Bundle source, dependency-source directions and checksums into one release-files ZIP, and stop creating sPDF-named installer and executable aliases.
- Select existing images placed directly on PDF pages to move, resize, or delete them, with undo and redo. Images inside groups or clipping scopes are excluded.
- Click an image or editable object in the editor to select it automatically; text clicks continue to edit or select text.
- Highlight editable objects on hover and resize selections with eight handles, image aspect locking and Shift-constrained movement. Organize position and size controls in the right properties panel.
- Delete selected objects with Delete, move them with arrow keys, cancel or clear selections with Esc, and hold Space to pan temporarily while keeping the editing state.

### Performance

- Open files faster when the reader is resident by forwarding launches before GUI initialization and reducing repeated interface translation during tab creation.
- Reduce installer and MSIX size by omitting unused video libraries, AVIF codecs, Qt web-display components and unused Qt translations while preserving GPU rendering, supported image imports and OCR process isolation.

## 1.34.8 - 2026-10-07

### Improved

- Select multiple files in the Open dialog and open each in its own tab, reusing existing tabs for already-open files.

### Fixed

- Ask before removing files that cannot be opened from Recent Files and Favorites, without deleting the original file.
- Refresh the entire window, including the title bar and child surfaces, after monitor scaling changes and window dragging ends.

## 1.34.7 - 2026-10-06

### Added

- Reopen closed documents with Ctrl+Shift+T, restoring their page and zoom.
- Move a tab to a new window from its context menu while preserving edits.
- Drag tabs out into new windows or into another window's tab strip, with insertion markers and Escape cancellation.

### Fixed

- Remove temporary backups after successful saves and automatically remove Windows save-lock files when saving ends.
- Fix false text-box overflow errors when replacing text that fits the original line box.
- Preserve original fonts, sizes and positions when editing a fragment within mixed-format text, such as a date or number.
- Fix failures when starting the editor workspace.
- Refresh window layout and native rendering surfaces after display scaling changes, without changing document zoom.
- Keep nested blends inside non-isolated Normal transparency groups on the GPU, and prepare luminosity masks before the first GPU frame.

## 1.34.5 - 2026-09-30

### Fixed

- Keep filled text without font outlines on the GPU by rendering the original text to transparent images and refreshing their resolution when zooming.

## 1.34.4 - 2026-09-29

### Fixed

- Keep pages with empty font glyphs on the GPU, preserving empty text clipping and visible text.

## 1.34.3 - 2026-09-29

### Performance

- Prepare nearby pages in the direction of travel and pause background work when the current page or available memory needs priority.
- Reuse prepared vector scenes across zoom changes while refining image resolution separately.

## 1.34.2 - 2026-09-29

### Performance

- Adjust rendering caches to available RAM and GPU memory, and prepare nearby pages in a low-priority background process while idle.
- Reuse GPU-rendered complex pages at the same scale to reduce repeated mask and transparency processing while scrolling. Very large or rotated pages retain direct rendering.
- Refresh the title bar and tab strip after the first document layout settles.

## 1.34.1 - 2026-09-28

### Improved

- Render more overlapping transparency and masked images on the GPU instead of rasterizing their regions on the CPU.
- Fix missing artwork in nested GPU transparency groups.

## 1.34.0 - 2026-09-27

### Added

- Open EPS files with an installed Ghostscript interpreter. Save edited results as PDF while preserving the EPS source.
- Ghostscript is not bundled. Install it separately to use EPS files.

### Improved

- Smooth enlarged photos and bitmap images on the GPU to reduce blocky pixels.
- Remove unnecessary pixel copies before GPU upload, redundant RGBA buffers for opaque images, and repeated hashing of shared image pixels.
- Distinguish PDF, AI and EPS file icons with extension badges and separate colors.

## 1.33.12 - 2026-09-27

### Improved

- Replace app and installer icons with a paper-and-leaf Leaflet mark and match the PDF file icon color.

## 1.33.11 - 2026-09-26

### Bug fixes

- Make GitHub release URL validation tolerant of harmless API URL formatting differences.

English | [한국어](CHANGELOG.ko.md)

## 1.33.10 - 2026-09-26

### Performance

- Start uncached GPU scene preparation in a separate process after the first preview has been painted.
- Reuse prepared scenes immediately in automatic and GPU modes, and persist worker results in the background.

## 1.33.9 - 2026-09-26

### Performance

- Calculate whole-file GPU cache hashes in the background without blocking rendering or GPU preparation.
- Defer cache writes until hashing completes and cancel pending work when a document changes or closes.

## 1.33.8 - 2026-09-24

### Performance

- Reuse immutable document snapshots during GPU preparation to avoid copying and recompressing large pages.
- Open worker input directly from disk to reduce temporary memory use.
- Export current pages separately for edited or encrypted documents to preserve rendering and isolation.

## 1.33.7 - 2026-09-24

### Improved

- Use Leaflet names for installers, executables, MSIX packages, and source release files.
- Preserve automatic updates from older versions and existing user settings.

## 1.33.6 - 2026-09-23

### Bug fixes

- Reserve space for the initial vertical scrollbar before rendering so fit-width zoom is accurate without drawing the page twice.

## 1.33.5 - 2026-09-23

### Bug fixes

- Recalculate fit-width zoom after the first render if a vertical scrollbar narrows the document viewport.

## 1.33.4 - 2026-09-23

### Improvements

- Add a small app icon beside Leaflet in the reader and editor title bars.
