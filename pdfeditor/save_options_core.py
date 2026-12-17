"""PDF save cleanup and image-PDF rasterization independent of the GUI."""

from itertools import chain
import math
import pymupdf as fitz

DEFAULT_RASTERIZE_DPI = 200
RASTERIZE_DPI_CHOICES = (150, 200, 300)
MAX_RASTERIZE_DIMENSION = 8192
MAX_RASTERIZE_PIXELS = 36_000_000

_STANDARD_METADATA_KEYS = (
    "title", "author", "subject", "keywords",
    "creator", "producer", "creationDate", "modDate",
)


class RasterizeCancelledError(Exception):
    """Raised when the user cancels rasterized PDF generation."""


def _illustrator_entries(pdf):
    """Locate Illustrator's private round-trip data without touching other apps.

    PieceInfo and its Illustrator entry may be direct or indirect dictionaries.
    Only detach the Illustrator entry; PDF layers and drawing resources remain.
    """
    owners = chain((pdf.pdf_catalog(),), (pdf.page_xref(index) for index in range(pdf.page_count)))
    for owner in owners:
        kind, value = pdf.xref_get_key(owner, "PieceInfo")
        if kind == "xref":
            dictionary = int(value.split()[0])
            key = "Illustrator"
        elif kind == "dict":
            dictionary = owner
            key = "PieceInfo/Illustrator"
        else:
            continue
        if pdf.xref_get_key(dictionary, key)[0] != "null":
            yield dictionary, key


def has_illustrator_editing_data(pdf):
    return next(_illustrator_entries(pdf), None) is not None


def strip_illustrator_editing_data(pdf):
    """Detach stale Illustrator data so reopening uses the edited PDF content."""
    for dictionary, key in _illustrator_entries(pdf):
        pdf.xref_set_key(dictionary, key, "null")


def strip_save_information(pdf, *, remove_metadata=False, remove_editing_data=False,
                           remove_illustrator_data=False):
    """Remove requested metadata and known application editing records."""
    if remove_metadata:
        pdf.set_metadata({})
        pdf.xref_set_key(-1, "Info", "null")
        pdf.xref_set_key(pdf.pdf_catalog(), "Metadata", "null")
    if remove_editing_data:
        for page in pdf:
            pdf.xref_set_key(page.xref, "SPDFObjects", "null")
    if remove_illustrator_data:
        strip_illustrator_editing_data(pdf)


def rasterize_pdf_document(source_pdf, output_path, *, dpi=DEFAULT_RASTERIZE_DPI,
                           remove_metadata=False, progress=None):
    """Render every page into a flat RGB image PDF so text/objects cannot be edited."""
    if (getattr(source_pdf, "is_encrypted", False) or
            bool((source_pdf.metadata or {}).get("encryption"))):
        raise PermissionError(
            "Password-protected PDFs cannot be saved as images because their security settings must be preserved."
        )
    if (isinstance(dpi, bool) or not isinstance(dpi, (int, float)) or
            not math.isfinite(dpi) or not 72 <= float(dpi) <= 600):
        raise ValueError("Image resolution must be between 72 and 600 DPI.")
    page_count = getattr(source_pdf, "page_count", 0)
    if page_count < 1:
        raise ValueError("Cannot save an empty PDF as images.")

    out = fitz.open()
    try:
        for index in range(page_count):
            if progress is not None and progress(index, page_count) is False:
                raise RasterizeCancelledError("Rasterized save cancelled.")
            page = source_pdf[index]
            rect = page.rect
            w = max(1.0, float(rect.width))
            h = max(1.0, float(rect.height))
            scale = min(
                float(dpi) / 72.0,
                MAX_RASTERIZE_DIMENSION / max(w, h),
                math.sqrt(MAX_RASTERIZE_PIXELS / (w * h)),
            )
            scale = max(scale, 1.0 / max(w, h))
            pix = page.get_pixmap(
                matrix=fitz.Matrix(scale, scale),
                colorspace=fitz.csRGB,
                annots=True,
                alpha=False,
            )
            try:
                new_page = out.new_page(width=rect.width, height=rect.height)
                new_page.insert_image(new_page.rect, pixmap=pix)
            finally:
                del pix

        toc = [
            [lvl, title, pno]
            for lvl, title, pno in source_pdf.get_toc(True)
            if 1 <= pno <= page_count
        ]
        if toc:
            out.set_toc(toc)

        if remove_metadata:
            out.set_metadata({})
            out.xref_set_key(-1, "Info", "null")
            out.xref_set_key(out.pdf_catalog(), "Metadata", "null")
        else:
            src_meta = source_pdf.metadata or {}
            preserved = {k: src_meta[k] for k in _STANDARD_METADATA_KEYS if src_meta.get(k)}
            if preserved:
                out.set_metadata(preserved)

        if progress is not None and progress(page_count, page_count) is False:
            raise RasterizeCancelledError("Rasterized save cancelled.")

        out.save(output_path, garbage=3, deflate=True)
    finally:
        out.close()
