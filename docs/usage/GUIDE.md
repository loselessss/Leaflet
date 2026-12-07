# Leaflet usage guide

**Right-click the moon** to choose document inclusion. Use the **View → Command bar** checkbox to hide or restore the ribbon.

Use the ribbon's **moon icon** to switch light/dark mode immediately. **View → Dark mode** offers
**Light mode / Dark mode (include document) / Dark mode (exclude document) / Follow Windows settings**. Your choice is remembered;
the PDF's original colors stay unchanged. The reader ribbon's **magic wand** opens the editor.

**Dark mode (include document)** darkens the app and document together; **exclude document** darkens only the app.
Light mode restores original document colors. The moon remembers the last inclusion choice.
Following Windows settings also switches document colors with the app, using that choice. Documents are included by default.
It adjusts bright paper and text while preserving pictures and dark areas when possible.
Paper-like scans can also be adjusted; complex or uncertain artwork may stay original.
Turn the option off for reference colors. Saving, printing and exporting remain unchanged.

The home screen shows **Reader mode / Editor mode**. **Switch to Editor / Switch to Reader** opens the other mode; the empty previous home closes after the new window is ready. The **Leaflet** Start menu entry
opens Reader; **Leaflet Editor** opens Editor. View → Display Renderer offers automatic,
GPU and CPU display plus a vector page cache limit. Both apply immediately. Switching
renderers preserves the current page, zoom, reading position and unsaved changes.

**Vector page cache (RAM)** controls in-session scene storage. **Disk cache (pages and previews)** controls storage for reopening PDFs. **CPU preview before the first GPU frame** defaults to off.

**Ctrl+F** opens matching page previews in the left panel. Click a red outline to jump to the match. Yellow marks on the thumbnail scrollbar show where matches appear in the full document. If a PDF has no searchable text, you can run OCR for the current search. The matches stay in the current tab.

Nearby vector pages are prepared sequentially based on scene sizes and available memory, without fixed page-count limits. Recent scenes remain ready;
displaced scenes are compressed in RAM. The packed tier uses at most one quarter of the cache budget,
charging in-flight source packets too. Edits, close and memory pressure
clear stale entries. Pages are never prepared eagerly across the entire document. Restored scenes may
still require GPU upload and composition.
While idle, nearby pages are also uploaded to the GPU one at a time, including complex pages.
GPU retention follows available VRAM and reserves room for the active page.

English | [한국어](GUIDE.ko.md)

A Windows PDF reader and editor with GPU-accelerated zooming and panning,
text editing, page organization, annotations, and offline OCR.


EPS opening requires [Ghostscript](https://www.ghostscript.com/releases/gsdnld.html) installed on the PC. Leaflet converts EPS to a private PDF for viewing and editing; save the result as PDF. Ghostscript is not bundled.

Modified AI files are saved as PDF. The Illustrator-compatible save checkbox is on by default and removes private editing data so Illustrator uses the current PDF content. Unchecking preserves existing data but may reopen old content. This does not create AI files or retain their layer/effect editing structure.

## Copy in reading order

Choose **Edit → Copy in reading order** or press **Ctrl+Shift+C**. If text is
selected, only that selection is copied; otherwise the current page is copied.
The local AI analyzes columns and paragraphs to arrange the original text.
It does not rewrite the text. Complex layouts may still need manual checking.
Scanned pages need OCR first. You can cancel analysis; model memory is released
after each job. Ordinary Ctrl+C keeps its existing behavior.

## Download

[Privacy policy / 개인정보 처리방침](../../PRIVACY.md)

**For the stable version, install Leaflet from [Microsoft Store](https://apps.microsoft.com/detail/9PCB1BH4WBDT?hl=ko-kr&gl=KR&ocid=pdpshare).**

The latest standalone installer is also available from [GitHub Releases](https://github.com/loselessss/Leaflet/releases/latest).

Launch **Leaflet** or **Leaflet Editor** from the Start menu.
Use **Edit → Open in editor** (Ctrl+E) in the reader or **Back to reader** in the editor to switch.
Press **F1** for the full usage guide.

## Features

- **Reading:** GPU rendering, zoom up to 3200%, search, bookmarks, draggable tabs that detach and merge,
  two-page view, and presentation mode.
  GPU scenes compile from native MuPDF events in Rust. Background reader jobs open the private PDF and prepare scenes in an independent Rust process; Python manages the window and page jobs. Text and stroked/text-clipping outlines stay vector. CPU mode remains the fidelity reference.
  Exact GPU updates plan temporary surface lifetimes and batch allocations within each tile; temporary storage has a fixed slot limit.
  Small complex isolated illustrations are compiled into bounded transparent images at the requested zoom quality; surrounding text remains vector. Illustration colors and edges can differ, so use CPU mode for a fidelity check.
  Raster alpha masks can be folded into their images to reduce composition and memory; filtered image edges may differ slightly.
  Completed alpha sources are released during preparation, keeping more source densities within the bounded GPU image budget.
  At high zoom, prepare only visible image regions with up to one screen of margin on each side; text and paths stay vector. New regions replace the previous detail scene in the background as you pan.
- **Editing:** Change text, fonts, sizes, and colors. Add rectangles and images,
  then move or resize them. Select existing direct PDF images to move, resize, or delete them.
  Magnetic alignment snaps moving objects to page/object edges and centers; toggle it in
  the toolbar or properties. Hold Ctrl for free movement with guides, or Shift for straight movement.
- **Pages:** Reorder, rotate, crop, merge, split, and extract pages.
  Adjust page size and bleed, or add binding and folding guides.
- **Artboards:** View multiple pages on the editor canvas, zoom and pan, or drag page labels to arrange their screen positions. Double-click a page for precise editing; PDF page order is unchanged.
- **Annotations:** Highlights and notes in the reader and editor; save into the original PDF or save a copy. Text watermarks are available in the editor.
- **OCR:** Recognize Korean and English scans locally and add searchable text.
- **Output:** Print, compress PDFs, and convert between PDFs and images.
  Save As offers optional removal of document metadata and Leaflet object re-editing information.

Click nearby fragments on the same line to edit them together, or drag a box around
several lines to edit a paragraph. Adjust box dimensions, alignment and line spacing
in the small palette, and check the PDF output preview. Use Ctrl+Enter to apply
paragraph edits; Enter inserts a line break. Overflow blocks application until corrected.

Text wraps within the selected box; it does not reflow the surrounding document,
and replacement fonts may look different. Objects added with Leaflet can be edited
again after saving. Click existing direct PDF images to select them in the editor;
images inside groups or clipping scopes and existing vector artwork are not yet editable.

## Shortcuts

Open **Annotations → Annotation Manager** (Ctrl+Shift+M) to search and manage
notes and highlights in a separate window. Close the left thumbnail/bookmark
panel directly with the X button in its header.

| Shortcut | Action |
| --- | --- |
| Ctrl+O / Ctrl+S / Ctrl+P | Open / save / print |
| Ctrl+F | Find text |
| Ctrl+E | Open the editor / toggle text editing |
| Ctrl+Shift+P | Page organization |
| Ctrl+Shift+A | Editor artboard overview / precise page editing |
| Ctrl+Z / Ctrl+Y | Undo / redo |
| Delete / Arrow keys / Shift+Arrow keys | Delete / move / move farther with an object selected on the editor canvas |
| Esc / Hold Space | Cancel a gesture or clear object selection / temporarily pan in the editor |
| Middle mouse button + drag | Pan the document horizontally and vertically without changing tools |
| F1 | Help |
