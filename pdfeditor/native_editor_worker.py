"""Headless editor for the native Qt shell. Input and replies are UTF-8 JSON."""
import json
from pathlib import Path
import sys

from .core import Document


def apply(doc, op):
    page, action = op["page"], op["action"]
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
    elif action == "note":
        doc.add_note(page, op["x"], op["y"], op["text"])
    elif action == "text":
        doc.add_text_box(page, (op["x"], op["y"]), op["text"], op["size"])
    elif action == "replace":
        span = doc.spans(page)[op["index"]]
        if span["text"] != op["original"]:
            raise ValueError("원본 텍스트가 변경되었습니다.")
        doc.replace_span(page, span["bbox"], span["origin"], op["text"], span["size"], span["rgb"])
    elif action == "bookmark":
        doc.add_bookmark(op["text"], page)
    elif action == "watermark":
        doc.add_watermark([page], op["text"])
    elif action == "crop":
        doc.crop_pages([page], op["fractions"])
    else:
        raise ValueError("지원하지 않는 편집 작업입니다.")


def execute(request):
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
        output = Path(request["output"])
        if output.suffix.lower() != ".pdf" or output.resolve() == source.resolve():
            raise ValueError("새 PDF 파일을 지정하세요.")
        doc.save_as(str(output), backup=False)
        return {"pages": doc.page_count}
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
