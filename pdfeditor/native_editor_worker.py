"""Headless editor and PDF tool worker. Input and replies are UTF-8 JSON."""
import json
from pathlib import Path
import sys

import pymupdf

from .binding_guides import add_guides
from .compression_core import compress_pdf_bytes
from .conversions import _atomic_pdf_save, images_to_pdf, write_image_atomic
from .core import Document
from .page_ranges import page_group_label, parse_page_groups


def apply(doc, op):
    action = op["action"]
    if action == "rename_bookmark":
        doc.rename_bookmark(int(op["index"]), op["title"])
        return
    if action == "delete_bookmark":
        doc.delete_bookmark(int(op["index"]))
        return
    if action == "reorder_bookmarks":
        raw_order = op["order"]
        if raw_order and isinstance(raw_order[0], (list, tuple)):
            pairs = [(int(item[0]), int(item[1])) for item in raw_order]
        else:
            existing = doc.bookmarks()
            pairs = [(int(existing[int(i)][0]), int(i)) for i in raw_order]
        doc.reorder_bookmarks(pairs)
        return
    if action == "replace_bookmarks":
        doc.replace_bookmarks([[int(e[0]), str(e[1]), int(e[2])] for e in op["entries"]])
        return
    if action == "reorder_pages":
        doc.reorder_pages([int(i) for i in op["order"]])
        return
    if action == "delete_pages":
        doc.delete_pages([int(i) for i in op["pages"]])
        return
    if action == "rotate_pages":
        degrees = int(op["degrees"])
        for p in op["pages"]:
            doc.rotate_page(int(p), degrees)
        return
    if action == "insert_blank":
        doc.ensure_editable()
        at = max(0, min(int(op.get("at", doc.page_count)), doc.page_count))
        w = float(op.get("width", 595.0))
        h = float(op.get("height", 842.0))
        doc._doc.new_page(pno=at, width=w, height=h)
        doc.invalidate_render()
        return
    if action == "crop_pages":
        pages = [int(i) for i in op["pages"]]
        fractions = tuple(float(v) for v in op["fractions"])
        doc.crop_pages(pages, fractions)
        return
    if action == "canvas_size":
        w = float(op["width"])
        h = float(op["height"])
        for p in op["pages"]:
            doc.set_page_canvas_size(int(p), w, h)
        return
    if action == "bleed":
        left = float(op["left"])
        top = float(op["top"])
        right = float(op["right"])
        bottom = float(op["bottom"])
        for p in op["pages"]:
            doc.set_page_bleed(int(p), left, top, right, bottom)
        return
    if action == "binding_guides":
        add_guides(
            doc,
            [int(i) for i in op["pages"]],
            edge=str(op.get("edge", "left")),
            offset=float(op.get("offset", 42.52)),
            inset=float(op.get("inset", 14.17)),
            width=float(op.get("width", 0.5)),
            dashed=bool(op.get("dashed", True)),
            gray=float(op.get("gray", 0.45)),
            mirror=bool(op.get("mirror", False)),
        )
        return
    if action == "watermark_pages":
        doc.add_watermark(
            [int(i) for i in op["pages"]],
            op["text"],
            fontsize=float(op.get("fontsize", 42)),
            opacity=float(op.get("opacity", 0.2)),
            angle=float(op.get("angle", -35)),
        )
        return

    page = op["page"]
    if not 0 <= page < doc.page_count:
        raise ValueError("페이지 범위를 확인하세요.")
    if action == "rotate":
        doc.rotate_page(page, op["degrees"])
    elif action == "move":
        target = op["target"]
        if not 0 <= target < doc.page_count:
            raise ValueError("이동할 페이지 범위를 확인하세요.")
        order = list(range(doc.page_count))
        order.insert(target, order.pop(page))
        doc.reorder_pages(order)
    elif action == "delete":
        doc.delete_pages([page])
    elif action == "insert":
        doc.insert_pdf(op["file"], at=page + 1)
    elif action == "ocr":
        doc.insert_ocr_text(page, op["items"])
    elif action == "highlight":
        rects = [tuple(float(v) for v in r) for r in op["rects"]]
        if not rects:
            raise ValueError("하이라이트 영역을 지정하세요.")
        doc.add_highlight(page, rects)
    elif action == "note":
        doc.add_note(page, op["x"], op["y"], op["text"])
    elif action == "edit_note":
        doc.set_note_text(page, int(op["xref"]), op["text"])
    elif action == "delete_annot":
        doc.delete_annot(page, int(op["xref"]))
    elif action == "text":
        doc.add_text_box(page, (op["x"], op["y"]), op["text"], op["size"])
    elif action == "replace":
        span = doc.spans(page)[op["index"]]
        if span["text"] != op["original"]:
            raise ValueError("원본 텍스트가 변경되었습니다.")
        size = float(op.get("size", span["size"]))
        doc.replace_span(page, span["bbox"], span["origin"], op["text"], size, span["rgb"])
    elif action == "bookmark":
        doc.add_bookmark(op["text"], page)
    elif action == "watermark":
        doc.add_watermark([page], op["text"])
    elif action == "crop":
        doc.crop_pages([page], op["fractions"])
    else:
        raise ValueError("지원하지 않는 편집 작업입니다.")


def _execute_tool(tool, request):
    if tool == "compress":
        source = Path(request["source"])
        output = Path(request["output"])
        preset = str(request.get("preset", "balanced"))
        data = source.read_bytes()
        after_bytes = compress_pdf_bytes(data, str(output), preset=preset)
        return {"output": str(output), "before_bytes": len(data), "after_bytes": after_bytes}

    if tool == "merge":
        files = [Path(p) for p in request.get("files", [])]
        if len(files) < 2:
            raise ValueError("병합할 PDF 파일을 2개 이상 선택하세요.")
        output = Path(request["output"])
        merged = pymupdf.open()
        try:
            for path in files:
                src = pymupdf.open(path)
                try:
                    merged.insert_pdf(src)
                finally:
                    src.close()
            _atomic_pdf_save(merged, str(output))
            return {"output": str(output), "pages": merged.page_count}
        finally:
            merged.close()

    if tool == "split":
        source = Path(request["source"])
        out_dir = Path(request["output_dir"])
        out_dir.mkdir(parents=True, exist_ok=True)
        doc = Document(str(source))
        try:
            groups = parse_page_groups(str(request["ranges"]), doc.page_count)
            created = []
            for group in groups:
                out_file = out_dir / f"{source.stem}_{page_group_label(group)}.pdf"
                doc.extract_pages(group, str(out_file))
                created.append(str(out_file))
            return {"files": created}
        finally:
            doc.close()

    if tool == "extract":
        source = Path(request["source"])
        output = Path(request["output"])
        pages = [int(i) for i in request.get("pages", [])]
        if not pages:
            raise ValueError("추출할 페이지를 선택하세요.")
        doc = Document(str(source))
        try:
            doc.extract_pages(pages, str(output))
            return {"output": str(output), "pages": len(pages)}
        finally:
            doc.close()

    if tool == "pdf_to_images":
        source = Path(request["source"])
        out_dir = Path(request["output_dir"])
        out_dir.mkdir(parents=True, exist_ok=True)
        fmt = str(request.get("format", "png")).lower()
        dpi = int(request.get("dpi", 200))
        ext = "jpg" if fmt == "jpeg" else fmt
        doc = Document(str(source))
        try:
            raw_pages = request.get("pages")
            pages = [int(i) for i in raw_pages] if raw_pages else list(range(doc.page_count))
            created = []
            for p in pages:
                if not 0 <= p < doc.page_count:
                    raise ValueError("페이지 범위를 확인하세요.")
                data = doc.page_image_bytes(p, fmt, dpi)
                out_file = out_dir / f"{source.stem}_p{p + 1:03d}.{ext}"
                write_image_atomic(data, str(out_file))
                created.append(str(out_file))
            return {"files": created}
        finally:
            doc.close()

    if tool == "images_to_pdf":
        files = [str(p) for p in request.get("files", [])]
        output = Path(request["output"])
        count = images_to_pdf(files, str(output))
        return {"output": str(output), "pages": count}

    if tool == "inspect_spans":
        source = Path(request["source"])
        page = int(request["page"])
        doc = Document(str(source))
        try:
            for operation in request.get("operations", []):
                apply(doc, operation)
            if not 0 <= page < doc.page_count:
                raise ValueError("페이지 범위를 확인하세요.")
            spans = [
                {
                    "index": idx,
                    "text": s["text"],
                    "bbox": [float(v) for v in s["bbox"]],
                    "size": float(s["size"]),
                }
                for idx, s in enumerate(doc.spans(page))
            ]
            return {"spans": spans}
        finally:
            doc.close()

    raise ValueError(f"지원하지 않는 도구 작업입니다: {tool}")


def execute(request):
    tool = request.get("tool")
    if tool:
        return _execute_tool(str(tool), request)

    source = Path(request["source"])
    doc = Document(str(source))
    try:
        doc.ensure_editable()
        if doc.password_protected:
            raise PermissionError("암호화된 문서는 현재 편집할 수 없습니다.")
        for operation in request.get("operations", []):
            apply(doc, operation)
        if "spans" in request:
            return {"texts": [s["text"] for s in doc.spans(request["spans"])]}
        in_place = bool(request.get("in_place", False))
        remove_metadata = bool(request.get("remove_metadata", False))
        remove_editing_data = bool(request.get("remove_editing_data", False))
        illustrator_compatible = request.get("illustrator_compatible", None)
        rasterize_dpi = request.get("rasterize_dpi", None)
        if rasterize_dpi is not None:
            if in_place:
                raise ValueError("이미지 PDF 저장은 원본을 덮어쓸 수 없습니다. 다른 파일을 지정하세요.")
            output = Path(request["output"])
            if output.suffix.lower() != ".pdf" or output.resolve() == source.resolve():
                raise ValueError("새 PDF 파일을 지정하세요.")
            doc.export_image_pdf(
                str(output),
                dpi=int(rasterize_dpi),
                remove_metadata=remove_metadata,
            )
            return {"pages": doc.page_count, "output": str(output), "rasterized": True}
        if in_place:
            doc.save_as(
                str(source),
                backup=False,
                remove_metadata=remove_metadata,
                remove_editing_data=remove_editing_data,
                illustrator_compatible=illustrator_compatible,
            )
            return {"pages": doc.page_count, "saved": str(source)}
        output = Path(request["output"])
        if output.suffix.lower() != ".pdf" or output.resolve() == source.resolve():
            raise ValueError("새 PDF 파일을 지정하세요.")
        doc.save_as(
            str(output),
            backup=False,
            remove_metadata=remove_metadata,
            remove_editing_data=remove_editing_data,
            illustrator_compatible=illustrator_compatible,
        )
        return {"pages": doc.page_count, "output": str(output)}
    finally:
        doc.close()


def main():
    try:
        result = execute(json.load(sys.stdin.buffer))
    except Exception as error:
        result = {"error": str(error) or type(error).__name__}
    sys.stdout.buffer.write(json.dumps(result, ensure_ascii=False).encode("utf-8"))
    return int("error" in result)


if __name__ == "__main__":
    sys.exit(main())
