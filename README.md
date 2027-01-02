# Leaflet

English | [한국어](README.ko.md)

A Windows PDF reader and editor with GPU-accelerated zooming and panning,
annotations, page organization, text editing, offline Korean/English OCR, and
native EPUB 2/3 reflow reading.

**Development: 1.45.2** · **Latest release: 1.45.1** · Windows · English and Korean

## Download

**Get the stable version from [Microsoft Store](https://apps.microsoft.com/detail/9PCB1BH4WBDT).**

Standalone installers are available from [GitHub Releases](https://github.com/loselessss/Leaflet/releases/latest).
See [release notes](docs/releases/RELEASE_NOTES.md) for recent improvements.

## What you can do

- **EPUB:** Open EPUB 2/3 ebooks directly with reflow reading (font size, margins, Auto/Light/Sepia/Dark themes, auto window-width reflow preserving reading position, TOC, search, bookmarks, and Save as PDF).
- **HWPX:** View paginated documents in Reader mode. Use Editor mode to update plain body or table-cell text and save the original HWPX format.
- **Read & Compare:** Zoom up to 3200%, pan smoothly, search, use bookmarks, two-page view, Split View (`Ctrl+\`), Visual Diff document comparison, real-size mm rulers/grid, and detach tabs into separate windows.
- **Home:** Browse PDF/EPUB/HWPX previews with compact favorites and the latest 30 recent files in one responsive, scrollable screen. Previews are saved for the next launch.
- **Appearance:** Switch Dark mode from the ribbon or View → Dark mode (with include/exclude document options) or follow Windows settings. Display colors never change the PDF file.
- **Copy in reading order:** Press Ctrl+Shift+C to analyze the selected text or current page locally. Model memory is released after each job.
- **Annotate, Forms & Sign:** Highlight + Note (`Ctrl+Shift+H`), notes, underline/strikeout, rectangle, arrow, freehand ink, click-to-select editing, customizable ribbon buttons, Annotation Manager with summary export, AcroForm filling, and Signature/Stamp (`Ctrl+Shift+S`).
- **Edit:** Double-click inline text editing, image replacement (embedded and added), permanent blackout redaction, object placement with magnetic guides, and Artboard overview (`Ctrl+Shift+G`).
- **Organize:** Reorder, rotate, crop, merge, split, and extract pages.
- **Recognize scans:** Add searchable Korean and English text with offline local OCR.
- **Protect & Export:** AES-256 encryption/decryption, PDF/A-2b archival export, Sanitize document, native Windows Share, print with overprint preview, compress PDFs, and visual Export (images/text/original images).

Launch **Leaflet** or **Leaflet Editor** from the Start menu. Switch with
**Edit → Open in editor** (Ctrl+E) or **Back to reader**, and press **F1** for help.

Text editing works within the selected line or box; replacement fonts may look different.
Some complex illustrations may look slightly different in GPU mode. Use CPU mode for an exact appearance check.
For editing details, shortcuts, and AI/EPS support, see the [usage guide](docs/usage/GUIDE.md).

## Documentation and development

| Looking for | Start here |
| --- | --- |
| All documentation | [Documentation index](docs/README.md) |
| Build and source availability | [Source and build guide](docs/development/SOURCE_CODE.md) |
| Development launch and tests | [Developer guide](docs/development/README.md) |
| Reader API | [Reader integration](docs/architecture/READER_INTEGRATION.md) |
| Current work and history | [Changelog](docs/releases/CHANGELOG.md) |

Application code is in `pdfeditor/`, native rendering code in `native/`, developer
tools in `tools/`, and packaging configuration in `packaging/`.
Run the development app with `python run.py` (or `python run_profile.pyw` for windowless QA with the function inspector) after setup.

## License and privacy

Leaflet's original code uses the [MIT License](LICENSE). Third-party components
retain their own terms; pure-native builds using AGPL PyMuPDF/MuPDF and LGPLv3 Qt 6 are subject to those terms.
See [third-party notices](licenses/LICENSES.md), [source availability](docs/development/SOURCE_CODE.md), and the [privacy policy](PRIVACY.md).
Contact: [loseless@naver.com](mailto:loseless@naver.com)
