# Leaflet Release Notes

## Unreleased (1.45.2)

## 1.45.1 - 2027-01-02

- Added `.epub` file associations (installer and MSIX), dedicated EPUB document/overlay icons, Home card icon rendering, and EPUB coverage across README, Help, and Usage Guide.
- Added an **Add annotation** dropdown button to the Reader command bar with a Fluent pen icon (`annotate`), aligned dropdown spacing and chevron indicator matching **Left Panel**, and **View → Ribbon menu** toggle support.
- Added in-document annotation click selection with a transparent-interior outline rectangle (`Delete`/`Backspace` to delete, `Enter`/double-click to edit notes, right-click highlight, `Esc`/outside-click to clear).
- Improved Home preview `CPU Worker` load balancing via dynamic LPT work-stealing in `RasterWorkerPool` and debounced off-worker cache directory pruning.
- Fixed **Presentation Mode (`F5`)** and **Full Screen (`F11`)** restore, hid top info and session-restore banners while presenting, added **Exit presentation (Esc)** to the presentation right-click menu, and fixed **Windows Aero Snap** (`Win+Arrow` and edge snapping) by correcting the `Qt::WindowType_Mask` check.
- Fixed sticky-note hover tooltips flickering and chasing the cursor by anchoring each tooltip once at the annotation bounding rect, and upgraded live **Arrow** and **Freehand ink** drawing previews to HiDPI antialiased rendering.
- Improved annotation accuracy with standard PDF `/NM` unique IDs and explicit `edit_note` missing-target errors, and improved **EPUB** relayout reading-position preservation across theme/margin CSS changes with normalized chapter text-anchor matching.
- Retired all unused legacy Python/PyQt5 GUI modules and legacy PyQt5-only tests while preserving the external `pdfeditor.app` embedded API and `d2d_backend` compatibility module.

## 1.45.0 - 2026-12-31

- Added direct **EPUB 2/3** reflow reading with a compact toolbar (font size, margin presets, Auto/Light/Sepia/Dark themes, automatic window-width reflow preserving your reading position, and **Save as PDF...**), integrated with table of contents, internal links, search, copy, bookmarks, recent files, favorites, session restore, split view, and printing.
- Added **image replacement** (for both existing embedded PDF images and newly added images) and **permanent blackout redaction** (permanently removing underlying text, vector art, and image pixels) in the **PDF Editor**.
- Added one-step **Highlight + Add Note...** (`Ctrl+Shift+H`), reorganized the right-click menu with an **Add annotation** submenu and Fluent icons throughout, added per-button visibility toggles under **View → Ribbon menu** (while keeping menus and shortcuts active), and added an **Add annotation** menu plus shape and freehand-ink filters in **Annotation Manager**.
- Upgraded core libraries for security and long-term support (**Qt 6.12.1 LTS**, **MuPDF 1.28.7**, **ONNX Runtime 1.32.0**, **NumPy 2.6.0**, and **rhwp 0.9.3**) and reduced packaged app size by about 10 MiB by sharing `Qt6Core.dll` with the OCR worker.
- Fixed **Windows Aero Snap** (`Win+Arrow` and edge snapping), missing English translations across recent features, freehand ink and shape annotation visibility/editing/hit-testing (including split-view sync and delete confirmations), automatic dismissal of the **Session Restore** banner when opening or switching documents, and full-document white-flash flickering on annotation edits via single-page in-place refreshes.

## 1.44.0 - 2026-12-29

- Added a Chrome-style non-blocking **Session Restore** prompt banner on startup (asking before reopening previous tabs, distinguishing unexpected exits, and preserving a **Restore previous tabs on startup** option in **Preferences → Startup & Language**).
- Added **Split View** (horizontal/vertical same-document panes) and **Compare documents (Visual Diff)...** (synchronized side-by-side & diff overlay, **Duplicate Document A**, **Top / Bottom** toggle, independent scroll/page navigation, and Documents-folder default picker), **advanced PDF annotations** (Underline, Strikeout, Rectangle, Arrow, Freehand ink), **Annotations sidebar**, **Annotation summary export** (`.md`/`.txt`), right-click **Add Bookmark**, **AES-256 encryption/decryption** inside **Save As → Save Options**, **Sanitize document...**, and matching Fluent styling for the **Annotation Manager** filter dropdown.

- Added **Real-size rulers (mm)** (`Ctrl+R`) and **Real-size grid (mm)** (`Ctrl+'`) to the View menu, **Per-monitor display size & aspect ratio calibration** in Preferences (auto-reading Windows EDID with optional manual overrides), the visual **File → Export...** dialog (Page Images, Text, Extract Original Images), **Clear cache** in Preferences, and completed P2 Reader/Editor parity recovery (including Artboard overview, docked live HWPX editor panel with memo jump, PDF/A-2b standard font embedding, Illustrator save-policy enforcement, and OCR deskew inverse rotation).

- Added **Share...** to the File menu and Reader command bar using the native Windows Share dialog (with an unsaved-annotation prompt and clipboard fallback if Windows Share is unavailable).
- Added author contact email (`loseless@naver.com`) and repository link to the About Leaflet and Open-source licenses dialogs.
- Replaced the truncated search thumbnail filter label with a matching 16px icon-only toggle button.
- Improved worker pool load balancing with idle round-robin assignment, wake-all signaling, active-worker EcoQoS propagation, and full `RasterWorkerPool` concurrency in power-saver mode (relying on Windows EcoQoS instead of throttling worker count); updated `leaflet-gpu-scene-worker` to rotate idle pool threads and report actual executing worker indices under `GPU Scene Worker` / `GPU Scene Worker #N`, separate from `CPU Worker #N`.
- Fixed all remaining P0 reliability, data-integrity, and responsiveness issues from the native Qt 6 audit (15/15 complete): unsaved reader annotation handoff and `displayPath` targeting for tools/in-place edits, xref preservation (`do_garbage=1`) across intermediate saves and undo replay, password propagation across encrypted PDF tools/merging/editing, non-blocking GUI paths for link hover, Annotation Manager loading, print rendering, and sync worker calls, embedded editor shortcut isolation, O(1) content isolation and batched OCR overlays, organizer rebase recovery cleanup and deferred internal drag reordering, safe HWPX editing/reloading with automatic flush of pending edits, and rotation/crop-preserving bleed and canvas sizing.
- Resolved all 14 P1 stability, parity, and lifecycle issues from the native Qt 6 audit covering Save Options/overwrite guards, inline text formatting/color/size preservation, batched OCR safety, object placement/multi-tab close/organizer confirmation, AcroForm multiselect/editable combos/CJK appearance, signature library reset, HWPX memo management, keyboard/scroll/zoom/rotation/bookmark/thumbnail LRU memory caps, OCR worker translations, unified language and `256`/`512 MB` disk cache settings, updater multi-process/cancel safety, single-instance multi-file/Unicode/IPC buffering and tab detach, home performance and embedded/read-only restrictions, and worker pool/scene pipe lifecycle robustness.

## 1.43.2 - 2026-12-27

- Fixed a critical stack buffer overflow crash when searching PDFs with multiple matches on a page (sized `fz_search_stext_page` `hit_mark` buffer to match the hit capacity).
- Fixed a stack overflow crash (`0xC00000FD`) on tall PDF pages caused by infinite `ThumbnailList` resize/layout recursion when toggling the scrollbar (stable width calculation, delayed layout, and re-entrancy guard).
- Fixed canvas signature/stamp placement being silently ignored, enforced copy/print permission checks across text selection, word lookup, reading-order copy, and printing, aborted canceled print jobs before committing `painter.end()`, eliminated `RasterWorkerPool::shutdown()` hangs on active workers, stopped intercepting `WM_DPICHANGED` so multi-monitor HiDPI scaling works normally, and cached `PdfBridge::isEncrypted` by file metadata to avoid repeated disk opens during painting.
- Fixed filtered search thumbnails appearing blank white by loading thumbnails for visible non-hidden rows and syncing item sizes when switching into search thumbnail mode.
- Fixed search selection jumping unexpectedly when filtering thumbnails, pressing `Enter` during input debounce stepping through stale hits, and page numbers failing to update in continuous scroll mode after jumping to a search match; reduced search chunks to 1 page for smoother responsiveness on large PDFs.

## 1.43.1 - 2026-12-27

- Upgraded the **Annotation Manager** into a modeless window with content/highlight-quote/author search, type filtering (All / Notes / Highlights / Other), sortable 4-column table, details preview pane, progressive page loading, comment editing for highlights/underlines/strikeouts/squiggly markups, built-in Undo/Redo/Save, context menu, and `Delete` shortcut.
- Enhanced **Copy in reading order** (`Ctrl+Shift+C`) to copy the **entire current page** when nothing is selected, upgraded multi-column ordering to handle full-width titles and abstracts without interleaving columns, and enforced copy-permission restrictions on encrypted PDFs.
- Enhanced **Page Organizer** with lazy viewport thumbnail loading, external PDF drag-and-drop insertion (with visual insertion guide and inserting before page 1), **Duplicate selected** (`Ctrl+D`), **Reverse order**, a **Select** menu (All / Odd / Even / Invert / Clear), a right-click context menu, and keyboard shortcuts (`Delete`, `Ctrl+Z/Y`, `Ctrl+A`, `Ctrl+S`).
- Fixed UI freezing during multi-page PDF search by opening the document once and scanning in small cancellable chunks on a dedicated search thread with live progress updates, and restored **red match boxes** on filtered search thumbnails where clicking a specific box jumps directly to that exact match.

## 1.43.0 - 2026-12-27

- Added **direct PDF form (AcroForm) filling and saving** in both Reader and Editor: click text fields (including Korean and multiline), checkboxes, radio buttons, combo boxes, and list boxes directly on the page to edit and save, with a compact form info banner and field highlight toggle.
- Added **PDF/A detection, read-only protection, and PDF/A-2b export**: PDF/A documents open read-only with a slim top info banner and an **Enable Editing** unlock button (with a confirmation prompt before entering the Editor). **File → Save as PDF/A...** in Reader and Editor plus the **Save as PDF/A-2b archival standard** option in Save Options write a compliant PDF/A-2b copy with an embedded sRGB ICC output intent and uncompressed metadata (encrypted PDFs are excluded per ISO 19005).
- Added **Signature/Stamp insertion** (`Ctrl+Shift+S` in Reader, **Signature/Stamp** button in Editor) featuring pen drawing, image upload with automatic white-background transparency and margin trimming, a saved signature/stamp library, opacity control, live drag-to-place preview (hold `Shift` for free aspect), one-click signature-field signing, and full Undo/Redo integration in the Editor.
- Restored the full **GitHub updater** experience: localized Markdown release notes (without raw HTML tags), trusted URL, file size, and SHA-256 verification, streaming downloads with real size and speed (`MB/s`), **Release page** button, accurate metered-connection size notice, and optional background download with silent install on closing the last window.
- Restored **non-destructive reader annotations** (Undo/Redo, Save/Save As, unsaved close prompt), **HWPX body/table/memo editing**, **in-page inline text editing** with custom TTF/OTF fonts and colors, **editor object arrangement** (add rectangles/images, move/resize/delete existing PDF images, magnetic alignment guides, mm properties panel), and the full **bilingual Help guide** with English UI translation wiring.
- Added **scanned PDF search OCR offer banner** and **search-result thumbnail filtering** with rotation-aware hit markers, **live renderer & cache settings** under **View → Display & Rendering** (propagating to open Editor windows with GPU unavailability fallback), **non-modifying annotation sidecar autosave** (`<file>.spdf-annotations.json` with SHA-256 verification and automatic restore on reopen), **Reader-to-Editor unsaved-annotation handoff prompt** (**Save** / **Discard** / **Cancel**), and **Korean standard dialog buttons** with expanded English UI translations.
- Fixed cropping rotated PDF pages (`90°`/`180°`/`270°`) so display coordinates map accurately to the underlying page area, and fixed Reader disk reloads to preserve pending unsaved annotations.
- Completed full **English and Korean localization** across Reader, Editor, dialogs, and background edit/OCR workers, eliminating untranslated Korean text in English mode as well as English worker errors, standard buttons, color picker dialogs, and text-input context menus in Korean mode.
- Fixed false encryption rejection on editable PDFs without an open password (while still blocking restricted-permission PDFs and displaying the **owner-password encryption algorithm and allowed/restricted permissions**), unified the Editor command bar (icon-only consistency, crisp dropdown chevrons, and full **Back to Reader** label without truncation), moved the Editor to **per-tab management** so the tab bar remains visible across Reader and Editor tabs with a 3-button close prompt (**Apply** / **Discard** / **Cancel**), replaced popup inline text editing with **on-canvas double-click inline editing**, fixed vertically stretched PDF/A and mode banners plus Korean default locale detection, fixed Page Organizer card page-number overlap and icon-only toolbar, and preserved the real document filename in Page Organizer and OCR dialogs.

## 1.42.0 - 2026-12-25

- Added **direct GPU rendering for password-protected PDFs** using anonymous memory pipes (no plaintext temp files or Home preview PNG caches) and Windows CNG `AES-256-GCM` encrypted SQLite disk caching for faster reopening of user-password documents.
- Redesigned the **PDF Editor** as an independent, non-modal Fluent workspace matching the reader (icon command bar with full labels and split save menu, left thumbnail/outline panel, status bar page jump and zoom box, live dark/light theme sync, mode info banner, and single-window reuse per document).
- Redesigned **Document OCR** into a preview-based studio with real-time per-page CPU preview, original comparison toggle, and per-page brightness/contrast adjustments (with Faint Scan and Dark Scan presets and bulk apply).
- Added direct-canvas click-to-edit text, click-to-add text, live drag-to-crop dimming mask, and automatic local background color cleanup when replacing text on scanned PDFs.
- Replaced the legacy bundled editor and OCR backends with pure-native standalone executables, added a persistent editor worker daemon with incremental edits, instant snapshot undo/redo, cached text-span lookup, and single-page thumbnail refresh, and removed PyInstaller/Python/OpenCV from the distribution (shrinking the package by ~71%, from 464 MiB to 135 MiB).

## 1.41.8 - 2026-12-24

- Added automatic Windows battery and power-efficiency mode detection (including Windows 11 Best Power Efficiency), preferring low-power GPUs, lowering background worker priority and concurrency, locking VSync, skipping next-page prefetch, easing scroll/zoom settling, pausing Home previews when minimized, and showing live 4-state power diagnostics (`전원 · 성능` / `전원 · 절전` / `배터리 · 성능` / `배터리 · 절전`) with exact cause tooltips.
- Skipped automatic update checks and update popup dialogs on metered or tethering connections while keeping manual **Help → Check for Updates...** available with a metered-connection notice.
- Added Precision Touchpad two-finger smooth scrolling and pinch zoom, mouse Back/Forward history navigation, `Ctrl+Tab` / `Ctrl+Shift+Tab` tab cycling, middle-click tab closing, and drag-and-drop reordering of Home Favorites cards synced with the Favorites menu.
- Refined the status bar with flat `[ − ] [ % ] [ + ]` vector zoom buttons and single most-visible-page numbering, replaced the tab close icon with a grayscale `×` button, fixed search bar icon and sidebar header alignment, and cleared open tabs on normal window close while preserving per-document reading positions and crash/update recovery.

## 1.41.7 - 2026-12-24

- Fixed partial blank regions when panning or zooming out after zooming in by scheduling background sharp-atlas requests after frame presentation, keeping the full-page GPU scene available as a background fallback, overlaying partial sharp tiles on top of the full background, and widening the high-zoom pan margin.
- Removed redundant full-path hover tooltips on Home screen Favorites and Recent Files thumbnail cards.

## 1.41.6 - 2026-12-23

- Restored automatic session and reading-position persistence across restarts (open tabs, window geometry, page, zoom, scroll, rotation, two-page view, and Reopen Closed Tab `Ctrl+Shift+T`), single-instance Explorer tab opening, New Window (`Ctrl+Shift+N`), tab tear-off, password-protected PDF viewing, and `.ai`/`.eps` opening with multi-file selection.
- Added in-reader PDF links (`Ctrl+Click` or Hand tool), double-click word selection, multi-column reading-order copy (`Ctrl+Shift+C`), highlights (`Ctrl+H`), sticky notes (`Ctrl+M`), Annotation Manager (`Ctrl+Shift+M`), and editable bookmarks (`Ctrl+B`, rename, delete, reorder, and TXT import).
- Added the redesigned **Page Organizer (`Ctrl+Shift+P`)** with multi-PDF merge and range split, **Full Document OCR (`Ctrl+Shift+R`)** with progress and cancel, PDF compression, PDF ↔ image conversion, Save Options / Save as Image PDF, HWP/HWPX PDF export with live file reload, and expanded PDF Editor tools (Save `Ctrl+S`, Crop, Canvas/Bleed, Binding Guides, Watermark, font-size text editing, and crash recovery).
- Reorganized the **View** menu into clearer submenus, added clickable favorite stars on Home cards, UI language switching (Korean/English), left-panel page number list, Firefox default-viewer policy toggle, improved multi-monitor DPI handling, and reduced installer size by removing unused runtime files.
- Fixed the default taskbar/Alt+Tab icon, multi-page GPU cache key collisions, Home preview & GPU disk-cache persistence, and corrupted/cropped rendering or window/scroll shifts when entering and exiting Presentation mode (`F5`) on high-resolution documents.

## 1.41.5 - 2026-12-21

- Migrated the distributed desktop app fully to the **standalone Native Qt 6 runtime** (PyQt5 removed from distributed builds to reduce install size), including a built-in Qt 6 PDF Editor (page management, text editing, notes, bookmarks, watermarks, current-page OCR, Save As, and undo/redo from the original copy) and **View → Display Color** (`Auto` / `CMYK` / `RGB`).
- Added read-only viewing support for legacy binary **Hangul (`.hwp`, HWP 5.x)** documents via the bundled `rhwp.exe` engine across both the Native Qt 6 GPU reader shell and the PDF Editor shell, with reading, search, copy, print, and PDF export.
- Restored the **multi-process parallel CPU raster worker pool** (`--raster-worker`, 4-band single-page parallel rendering, duplicate page-1 thumbnail reuse, and largest-first home preview scheduling), re-enabled parallel GPU scene workers (`--transfer-workers 2`), removed redundant initial CPU rasterization in GPU mode, and added per-worker lanes in the separate Qt 6 Function Inspector.
- Matched sidebar thumbnail spacing (`4px`) and padding, fixed Start-menu shortcut mode handling in Qt 6, fixed OCR 2-column line detection/truncation, and fixed false GPU crash recovery prompts after updates or Windows session shutdown.

## 1.41.4 - 2026-12-17

- Added **Save as Image PDF (non-editable)** in **Save As**, with 150, 200, and 300 DPI choices while keeping the current editable tab open when saving to a new file.
- Added the **Native Qt 6 + DirectX 12 GPU reader shell** with unified frameless tabs, Fluent vector icons, dark/light themes, **Preferences (`Ctrl+,`)**, **Continuous scroll / Single-page view** switching (`View` menu & ribbon toggle), **Integrated Print Preview with Overprint simulation (`Ctrl+P`)**, **direct status-bar page jump (`Ctrl+G`)**, **quick switch to the PDF Editor (`Ctrl+E` / Home "Open Editor")**, HWPX preview support, and corrected print margin centering.
- Reduced installer payload size by building a slimmer HWPX preview engine (`rhwp.exe`) and trimming unused Qt5 modules, plugins, and debug symbols from the desktop bundle.
- Raised DX12 GPU scene path segment (524,288) and image memory (64 MiB) limits with automatic solid-fill splitting, added CMYK/Luminosity 3D LUT GPU import and clipped zoom viewport refinement, and improved CPU fallback crisp zooming and tab stability.
- Moved reading position writes out of process, deferred heavy startup imports, and prioritized visible viewport rendering during zoom and pan.

## 1.41.3 - 2026-12-14

### Improvements and fixes

- Fixed a DirectX 12 rendering failure on pages containing patterned Type 3 glyphs.
- Reused repeated glyph outlines to speed up page preparation.
- Documents with repeated GPU rendering failures now switch to CPU rendering.
- Improved parallel processing while zoomed in and color compositing for CMYK pages.
- CPU workers now stay available across documents. The sidebar and page organizer prioritize visible thumbnails and share them when disk caching is available.
- Corrected GPU compositor and tile labels and renamed the shared PDF raster worker.

## 1.41.2 - 2026-12-13

### 버그 수정

- Fixed a crash during GPU refinement when zooming into complex PDFs.
- Added transparent taskbar icons for light and dark themes in the Store package.
- Fixed a crash when opening or scrolling certain PDFs with GPU rendering.

## 1.41.1 - 2026-12-10

- Accelerated sharp rendering and native DirectX 12 display for complex vector illustrations, strokes, hairlines, meshes, patterns, rotated views, images, transparency groups, and soft masks so pages open, zoom, and pan faster.
- GPU rendering adjusts how it splits the visible area, reuses recently drawn zoomed tiles, displays prepared pages while the disk cache saves them, and keeps costly pages ready longer.
- On supported systems, DirectStorage can restore cached GPU vectors and sharp tiles when the optional runtime is included.
- Tab titles now show each PDF's color space and renderer badge by default (`[RGB/GPU]`, `[CMYK/GPU]`), with display choices available in View and Preferences.
- Fixed a freeze that could occur when zooming in and out repeatedly, and improved responsiveness when multiple CPU raster tiles render at once.

## 1.41.0 - 2026-12-07

- Check overprint in print preview and choose RGB or CMYK proof for CPU display.
- Yellow marks on the search thumbnail scrollbar show where matches occur. For scanned PDFs, Leaflet offers OCR search.
- Nearby pages prepare more efficiently, and the Microsoft Store build shows renderer and cache settings again.
- Click Leaflet next to the tabs to return home while keeping documents open.
- Windows Explorer uses different thumbnail badge colors for supported formats, and Leaflet keeps page previews ready longer.

## 1.40.4 - 2026-12-05

- When you pan across a complex PDF, newly visible areas can sharpen faster.
- The renderer menu clearly labels the RAM and disk cache settings.
- The first GPU view opens without a CPU preview by default. You can enable the preview in the renderer menu.

## 1.40.3 - 2026-12-05

- Search with Ctrl+F or from the ribbon’s Left Panel menu. Click a red outline on a page preview to jump to the match.
- When you zoom into a complex PDF, the visible area sharpens first. Panning at the same zoom reuses the part that was already drawn.
- Leaflet reuses sharper first-page previews when you reopen a PDF. Lightweight PDFs can open directly on the GPU, and you can keep using the reader while previews or CPU-rendered tiles load.
- Scroll the page thumbnails with the mouse wheel. PDF file previews in Windows now have a red Leaflet badge.
- Documents opened through Leaflet’s embedded module have separate file history from the standalone app.
- The reader checks for existing text only when you run OCR.

## 1.40.2 - 2026-12-03

- The editor checks for unsaved work to recover, reducing reader startup delays.
- Large PDFs sharpen sooner after zooming in GPU mode. Panning also takes fewer GPU copy operations.
- Keep zooming and scrolling while page thumbnails load in the sidebar.
- Improve document icons in Windows 11 Explorer, including extra large views.
- Preview PDF files on the desktop and in File Explorer, with a small Leaflet badge in the lower-right corner.

## 1.40.1 - 2026-12-02

- Added support for HWPX documents.
- Report pages that could not be rendered on the GPU from the renderer menu.
- Improve Store file-association icons for PDF, AI, EPS and HWPX on high-DPI screens.
- View, edit, and add HWPX memos in Reader and Editor modes.
- Jump to HWPX memos attached to empty table cells or repeated text.
- Show progress at the bottom left when opening a document or preparing a page after navigation.
- Keep text and lines sharp while zooming in PDFs when the GPU can draw the page fast enough.
- Reduce preview flicker when zooming PDFs with complex transparency, and keep the renderer label stable when switching tabs.

- Reduced GPU copying when zooming in on complex PDFs by reusing the same background for curved edges and transparency masks.
- Zoomed pages with overlapping transparency effects become sharp sooner.
- Fixed white blocks around transparent artwork when zooming in closely on some PDFs.
- Fixed a brief flash of two small windows at startup.

## 1.39.6 - 2026-11-30

- The app now exits when its last window closes.

- Display zoomed illustrations with overlapping transparency effects faster while preserving their edge colors.

## 1.39.5 - 2026-11-30

- Keep more complex transparency groups on the GPU.

- Prepare complex PDF pages faster by sharing rendering work and reducing image and mask memory use.
- Reduce white and purple flashes while zooming PDFs with complex transparency.

## 1.39.3 - 2026-11-20

- Zoom and pan more smoothly in complex PDFs. Supported pages switch directly from the preview to a sharp GPU view and can reuse already prepared areas when you move back.
- Use less memory when zooming into large pages and illustrations with many gradients.
- Fix clipped circular highlights and reduce color changes while zooming into some PDFs with transparency.
- Click the left panel title to switch between page thumbnails and a compact page list.

## 1.39.2 - 2026-11-17

- Find PDFs from home-screen previews. Favorites and the latest 30 recent files share one scrollable screen that adapts to window width. Saved previews reopen quickly and are removed when files leave both lists.
- Show saved home previews more quickly after restarting the app.
- Clearly label GPU-rendered documents containing images and distinguish pages that include CPU-rendered regions.
- Improve GPU preparation for color-managed images, transparency masks, and repeating patterns.
- Reduce preparation time and cache size for some PDFs containing JPEG photos.
- Use the GPU path for small JPEG previews and avoid repeated preparation when full-resolution images are already ready.
- Prepare nearby pages concurrently for smoother navigation in multi-page documents.

## 1.39.1 - 2026-11-08

- Keep up to 50 recent files.
- Improve GPU preparation while zooming and panning complex pages.
- Reduce temporary memory use for some complex transparency effects.

## 1.39.0 - 2026-11-06

- Prepare more nearby pages using available memory and keep compressed vector scenes in RAM to reduce repeated preparation when revisiting pages.
- Choose whether dark mode includes documents. Bright paper and text become easier to read while pictures and already-dark areas are preserved when possible. Original PDFs stay unchanged.
- Set appearance from the ribbon moon or View menu, and right-click the moon to choose document inclusion. Title bars and document tabs follow the theme too.
- Switch Reader and Editor from the home screen, or open editing from the ribbon magic wand.
- Align ribbon icons and remove unnecessary navigation buttons. Show or hide the command bar from View, and prevent accidental hiding from its right-click menu.

## 1.38.0 - 2026-11-05

- Switch CPU/GPU display from the View menu without restarting or losing your place.
- Zoom, pan and return to recent pages more smoothly, avoiding duplicate rendering of complex illustrations after zooming. Adjust the vector page cache from the View menu.
- Keep more text and complex illustrations sharp with GPU acceleration, including large images and transparent artwork.
- Follow Windows light/dark mode and simplify the reader toolbar. Open editing tools from the Edit menu or Ctrl+E.
- Open Reader and Editor from separate shortcuts and see the current mode on the home screen.
- Copy multi-column text in reading order with Ctrl+Shift+C. Analysis runs locally and releases model memory when finished.
- Reduce installation size and improve OCR startup and model downloads.

Some illustration colors or highlights may differ slightly. Use CPU mode when checking the exact appearance.

## 1.37.5 - 2026-11-03

- Show CPU and GPU responsibilities more clearly in the rendering status tooltip.

## 1.37.4 - 2026-11-02

- Zoom documents up to 3200% while keeping high-zoom memory use bounded.
- Improve responsiveness while GPU pages become ready and reduce temporary memory use in CPU display mode.
- Improve two-finger touchpad scrolling so documents move diagonally and do not turn pages unexpectedly during diagonal movement.

## 1.37.3 - 2026-11-01

- Prepare complex PDF pages faster when opening documents and switching pages.
- Reduce memory use when viewing PDFs, including page previews and thumbnails.
- Reduce waiting when returning to previously opened PDFs.
- Improve GPU display reliability and show accurate display status and reasons for switching to CPU mode.

Some illustrations may show slight differences in colors or edges. Use CPU mode when you need to check the exact appearance.

## 1.37.2 - 2026-10-28

- Use a dedicated left-sidebar icon for the panel button so its purpose stays clear, including when the panel is hidden.

## 1.37.1 - 2026-10-26

- Improve high-zoom GPU rendering by preparing visible image regions and nearby areas in advance, reducing image memory while keeping text and paths sharp.
- Reduce preparation time, memory use and transparency composition work for complex PDFs. Some illustration colors and filtered edges may differ slightly; use CPU mode when exact appearance matters.
- Pan reader and editor views horizontally and vertically by holding the middle mouse button and dragging, without switching tools.
- Exclude temporary files, including Outlook attachment copies, from Recent Files on the home page and menu.
- Name the main Start menu and desktop shortcuts simply Leaflet.

## 1.37.0 - 2026-10-21

- Improve GPU rendering of complex PDF pages by reducing intermediate transparency, clipping and mask composition work. Keep text and vectors at full display resolution; antialiased effect edges may differ slightly.
- Reduce GPU scene preparation overhead and memory use on complex pages.
- Place images and objects with magnetic edge/center alignment. Toggle it in the toolbar or hold Ctrl for free movement with alignment guides.
- Search, navigate, edit comments and delete annotations in a separate management window, with document saving and undo/redo.
- Close the left thumbnail/bookmark panel directly using its X button.

## 1.36.0 - 2026-10-15

Reader mode now supports highlights and notes. Save applies them to the original PDF, while Save As creates a separate copy.

- Undo and redo annotation changes, with unsaved-change checks when closing a document or switching to the editor.
- View multiple pages on the new editor artboard canvas. Zoom, pan and arrange their screen positions, then double-click a page to edit it. Screen arrangement does not change PDF page order.
- Choose Illustrator-compatible PDF saving, enabled by default, to prevent stale editing data from restoring old pages or content. Uncheck it to preserve existing data; this does not recreate the original AI layer or effect editing structure.

## 1.35.1 - 2026-10-09

- Improve zoom responsiveness on complex GPU-rendered pages and progressively restore sharp detail after zooming stops.
- Reuse rendered results across zoom levels and pans, adjusting the GPU cache to available memory to reduce repeated rendering.

For the **stable version**, install Leaflet from [Microsoft Store](https://apps.microsoft.com/detail/9PCB1BH4WBDT).

## 1.35.0 - 2026-10-08

- Select existing direct PDF images automatically to move, resize or delete them, with undo and redo.
- Improve object selection feedback, eight-direction resizing, image aspect locking and the right properties panel. Add Delete, arrow-key movement, Esc and temporary panning with Space.
- Choose document metadata and Leaflet object re-editing information removal independently in Save As; both are off by default.
- Bundle supporting release files into one ZIP and stop creating sPDF installer and executable aliases.
- Reduce package size without changing PDF rendering or OCR functionality.
- Reduce file-opening delay with reader residency and faster tab preparation.

## 1.34.8 - 2026-10-07

### Improvements and fixes

- Refresh the complete window after moving between monitors with different display scaling.
- Remove unavailable files from Recent Files and Favorites after confirmation, without deleting the original file.
- Open multiple selected files in separate tabs and reuse tabs for files that are already open.

## 1.34.5 - 2026-09-30

- Fixed CPU fallback for filled text whose font provides no vector outlines, preserving the original font with transparent text images.

## 1.34.4 - 2026-09-29

- Fixed unnecessary CPU rendering on pages containing empty font glyphs.

## 1.34.3 - 2026-09-29

- Prepare nearby pages in your direction of travel while prioritizing the current page.
- Reuse prepared vector scenes when zoom changes and refine images in the background.

## 1.34.2 - 2026-09-29

- Adjust rendering caches to available memory and prepare nearby pages in the background while idle.
- Reduce repeated mask and transparency processing when scrolling complex GPU-rendered pages at the same scale.
- Refresh the title bar and tabs after the first document layout settles.

## 1.34.1 - 2026-09-28

- More transparent artwork now renders on the GPU, reducing CPU rasterization.
- Fixed missing shapes in nested transparency groups.

## 1.34.0 - 2026-09-27

- Smoother photo and bitmap enlargement.
- Faster GPU preparation with less temporary memory use.
- Color-coded PDF, AI and EPS file icons with extension labels.
- Open EPS files and save as PDF. Requires a separate Ghostscript installation.

## 1.33.12 - 2026-09-27

### 개선

- Replace app and installer icons with a paper-and-leaf Leaflet mark and match the PDF file icon color.

## 1.33.11 - 2026-09-26

### Bug fixes

- Improve GitHub release URL validation for automatic updates.

## 1.33.10 - 2026-09-26

### 성능 개선

- Start uncached GPU scene preparation in a separate process after the first preview has been painted.
- Reuse prepared scenes immediately in automatic and GPU modes, and persist worker results in the background.

## 1.33.9 - 2026-09-26

### 성능 개선

- Calculate whole-file GPU cache hashes in the background without blocking rendering or GPU preparation.
- Defer cache writes until hashing completes and cancel pending work when a document changes or closes.

## 1.33.8 - 2026-09-24

### 성능 개선

- Reuse immutable document snapshots during GPU preparation to avoid copying and recompressing large pages.
- Open worker input directly from disk to reduce temporary memory use.
- Export current pages separately for edited or encrypted documents to preserve rendering and isolation.

## 1.33.7 - 2026-09-24

### 개선

- Use Leaflet names for installers, executables, MSIX packages, and source release files.
- Preserve automatic updates from older versions and existing user settings.

## 1.33.6 - 2026-09-23

- Add a small Leaflet icon beside the title in reader and editor windows.
- Keep fit-width zoom accurate when a vertical scrollbar appears on first display, without rendering the page twice.

## 1.33.5 - 2026-09-23

- Add a small Leaflet icon beside the title in reader and editor windows.
- Keep fit-width zoom accurate when a vertical scrollbar appears on first display.

## 1.33.4 - 2026-09-23

- Add a small app icon beside Leaflet in the reader and editor title bars.

## 1.33.3 - 2026-09-23

- Use Leaflet consistently in the interface and installer, and explain the reader and editor roles on the start page.
- Make the top, bottom and corner resize targets easier to grab in reader and editor windows.
- Speed up image-mask conversion and reuse repeated gradient-opacity calculations without changing rendered output.

- Avoid rendering the first page twice while the initial window layout settles.
- Reduce repeated UI translation work and prepare thumbnails one at a time to keep document opening responsive.

## 1.33.2 - 2026-09-23

- Reduce unnecessary native window-message processing.
- Skip delayed initial page layout after document closure or completed initialization.

## 1.33.1 - 2026-09-21

- Right-click a document tab to save, print, open its folder or close it.

- Configure language, startup, rendering and system integration in Help → Preferences.
- Put installers and their matching source files together under one release.

## 1.33.0 - 2026-09-20

- Edit fragmented text together, or drag several lines to edit a paragraph inside a box.
- Adjust box size, alignment and line spacing with a PDF output preview and overflow checks.
- Show the Leaflet name at the far left of the title bar.
- Avoid CPU fallback for harmless empty fill operations emitted by PDF generators.

## 1.32.2 - 2026-09-14

- Align the title-bar divider beneath tabs and window controls in both workspaces.
- Align update dialog buttons and show download percentages without clipping; format release-note headings.
- Fix unnecessary CPU fallback and duplicate glyphs when PDF text maps one glyph to multiple characters.

## 1.32.1 - 2026-09-13

- Installer downloads are separate from the linked source archives.
- Add preparation for MSIX packaging.

## 1.32.0 - 2026-09-12

- Edit text directly on the page with a small font, size and color palette. Apply with Enter or cancel with Esc.
- Add printable binding or folding guides with page ranges, line styles and mirrored even pages, then save as PDF.

- Reduce interface stalls while preparing complex pages for GPU display.
- Correct the status shown when GPU preparation fails.

## 1.31.1 - 2026-09-11

- Reader and editor toolbars now share the same spacing, icon sizes and button colors.
- **Cleaner editor toolbar:** Object selection, rectangle insertion and image placement now use compact icons with tooltips.
- **Consistent workspace controls:** Reader/editor switching uses the same compact visual style, and the caption divider now spans the full window width.

## 1.31.0 - 2026-09-11

- **Zoom refinement:** Reuse supported vector content while images are refreshed in the background, including in GPU-priority mode.
- **Cache continuity:** App-only updates no longer discard GPU disk caches. This rendering-format upgrade requires one initial rebuild; later rendering or document changes still invalidate incompatible caches.
- **License:** sPDF's original source code is now provided under the MIT License. Bundled third-party components retain their own licenses.

- **Object placement:** Add rectangles and images. Select an object to move it, or drag its corner handle to resize it. Dragging shows an outline preview; Esc cancels the drag.

- **Precise properties:** Enter position, width and height in millimetres in the collapsible object properties panel.
- **Continue editing:** Save the PDF and reopen it to edit sPDF-created objects again. Undo and redo follow the same order as other document edits.
- **Faster first GPU scene:** Repeated calculations and oversized image color conversion are reduced even without a saved scene cache. Some image edges may look slightly different; original PDF content and CPU rendering are unchanged.

Existing PDF artwork is not converted into editable objects. Full-content drag previews, multiple selection and text frames are not included yet. Other PDF tools may remove the editing information; changed page boxes or rewritten object streams disable re-editing of the affected objects.
