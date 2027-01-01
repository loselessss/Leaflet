# Leaflet usage guide

English | [한국어](GUIDE.ko.md) · [Privacy policy / 개인정보 처리방침](../../PRIVACY.md)

A Windows PDF reader and editor with GPU-accelerated zooming and panning, annotations, page organization, text editing, offline Korean/English OCR, EPUB 2/3 reflow reading, and read-only Hangul (`.hwp`/`.hwpx`) viewing.

## Download

**For the stable version, install Leaflet from [Microsoft Store](https://apps.microsoft.com/detail/9PCB1BH4WBDT?hl=ko-kr&gl=KR&ocid=pdpshare).**

The latest standalone installer is also available from [GitHub Releases](https://github.com/loselessss/Leaflet/releases/latest). Standalone builds support **Help → Check for Updates...** and automatic checks every 24 hours (disabled in embedded mode and Store builds).

## Getting started and session restore

- Launch **Leaflet** (reader) or **Leaflet Editor** from the Start menu. Open the editor from **File → Open Editor (`Ctrl+E`)** or the Home screen button.
- Open tabs, active tab, window geometry, and per-document page, zoom, scroll position, rotation, and two-page view are automatically saved on exit and restored next launch.
- Double-clicking a document in Explorer adds it as a tab in an existing Leaflet window. **File → New Window (`Ctrl+Shift+N`)**, tab tear-off / **Move Tab to New Window**, and **Reopen Closed Tab (`Ctrl+Shift+T`)** are supported.
- Click the star icon on any Favorites or Recent card on the Home screen to add or remove it.

## Supported file formats

- **PDF** — Password-protected PDFs prompt for a password and respect document editing/copying restrictions.
- **EPUB (`.epub`)** — Direct EPUB 2/3 reflow reading with font size, margins, Auto/Light/Sepia/Dark themes, automatic window-width reflow preserving reading position, TOC, search, bookmarks, split view, printing, and Save as PDF.
- **Hangul (`.hwp`, `.hwpx`)** — Read-only viewing with search, text copy, print, **File → Export to PDF...**, and automatic reload when the source file changes.
- **Illustrator (`.ai`) · EPS (`.eps`)** — Multi-file open is supported. EPS requires [Ghostscript](https://www.ghostscript.com/releases/gsdnld.html) installed on the PC to convert to a temporary PDF. Modified AI files save as PDF.

## Menus

- **View**
  - **Zoom** — Zoom in/out, `Alt+Wheel` 1% fine zoom, Fit Width (`Ctrl+0`), Fit Page (`Ctrl+9`), Actual Size (`Ctrl+1`).
  - **Page Navigation** — Go to Page (`Ctrl+G`), Previous/Next Page, Back/Forward view history (`Alt+←` / `Alt+→`).
  - **Page Layout · Rotate** — Continuous scroll / single-page view toggle, Two-Page View (`Ctrl+Shift+2`), Rotate Left/Right.
  - **Left Panel** — None, Thumbnails, Page Number List, Bookmarks, Search (`Ctrl+Shift+B` to cycle).
  - **Mouse Tool** — Text Select or Hand tool.
  - **Dark Mode** — Follow Windows, Light, Dark (include document), Dark (UI only). Click the moon icon on the command bar to toggle, right-click to choose document inclusion.
  - **Display & Rendering** — **Display Renderer** (Auto/GPU/CPU, rendering diagnostics and copy), **Display Color** (Auto/CMYK/RGB), **Tab Status Badge**.
  - **Presentation (`F5`)**, **Full Screen (`F11`)**, and **Command Bar** toggle.
- **Tools**
  - **Page Organizer (`Ctrl+Shift+P`)** — Reorder, rotate, merge (insert) multiple PDFs, extract/split ranges, and delete pages in one window.
  - **Document OCR (`Ctrl+Shift+R`)** — Progress, cancel, and engine selection for offline Korean/English searchable text layers.
  - **Compress PDF**, **PDF → Images**, **Images → PDF**, and **Save Options / Image PDF**.
- **Edit / Annotations / Bookmarks**
  - In-reader PDF internal links and external web/mail links (`Ctrl+Click` or Hand tool click), double-click word selection, and multi-column **Copy in Reading Order (`Ctrl+Shift+C`)**.
  - **Highlight (`Ctrl+H`)**, **Add Note (`Ctrl+M`)**, **Annotation Manager (`Ctrl+Shift+M`)**, and editable bookmarks (`Ctrl+B` add, right-click rename/delete/reorder/TXT import).
  - The editor provides **Save (`Ctrl+S`)**, text/font-size/color editing, crop margins, canvas size/bleed, binding/folding guides, watermarks, and crash recovery. Text editing replaces content within the original line or box rather than reflowing the whole page.
- **File / Preferences / Help**
  - **Print (`Ctrl+P`)** preview includes an overprint option.
  - **Preferences (`Ctrl+,`)** covers UI language (Korean/English), renderer, cache limits, and **PDF Default App / Browser Settings...**.
  - **Help** provides Usage Guide (`F1`), **Check for Updates...**, **Open-Source Licenses...**, and About.

## Shortcuts

| Shortcut | Action |
| --- | --- |
| `Ctrl+O` / `Ctrl+S` / `Ctrl+P` | Open / Save (Editor) / Print |
| `Ctrl+F` / `F3` / `Shift+F3` | Find / Find Next / Find Previous |
| `Ctrl+G` | Go to Page |
| `Ctrl+E` | Open Editor |
| `Ctrl+H` / `Ctrl+M` | Highlight Selection / Add Note |
| `Ctrl+Shift+M` | Annotation Manager |
| `Ctrl+B` | Add Bookmark |
| `Ctrl+Shift+C` | Copy in Reading Order |
| `Ctrl+Shift+P` | Page Organizer (with merge & split) |
| `Ctrl+Shift+R` | Document OCR |
| `Ctrl+Shift+T` / `Ctrl+Shift+N` | Reopen Closed Tab / New Window |
| `Ctrl+0` / `Ctrl+9` / `Ctrl+1` | Fit Width / Fit Page / Actual Size |
| `Alt+Wheel` / `Alt+-` | 1% Fine Zoom |
| `Ctrl+Shift+2` / `Ctrl+Shift+B` | Two-Page View / Cycle Left Panel |
| `F5` / `F11` / `F1` | Presentation / Full Screen / Help |
