"""Headless PDF raster server; never imports Qt or OCR engines."""
import json
import math
import sys

MAX_PAGE_BYTES = 256 * 1024 * 1024


def main():
    import pymupdf
    source = sys.stdin.buffer
    output = sys.stdout.buffer
    document = None
    try:
        pooled = "--raster-role=pool" in sys.argv
        displays = {}
        for line in source:
            request = json.loads(line)
            if pooled and request.get("release"):
                displays.clear()
                document.close()
                document = job = page = display = pixels = None
                pymupdf.TOOLS.store_shrink(100)
                output.write(b'{}\n')
                output.flush()
                continue
            if document is None or "job" in request:
                displays.clear()
                if document is not None:
                    document.close()
                    display = None
                job = request["job"] if pooled else request
                document = pymupdf.open(job["path"])
                if document.needs_pass and not document.authenticate(job.get("password") or ""):
                    raise ValueError("PDF password is incorrect")
                cmyk = job.get("color_mode") == "cmyk"
                colorspace = pymupdf.csCMYK if cmyk else pymupdf.csRGB
                pixel_budget = min(job.get("max_page_bytes", MAX_PAGE_BYTES), MAX_PAGE_BYTES)
                if not pooled:
                    continue
            index = request["page"]
            page = document[index]
            longest = max(page.rect.width, page.rect.height)
            zoom = request.get("zoom", job.get("zoom"))
            if zoom is None:
                zoom = max(1., min(6., job["target"] / longest))
            clip = page.rect if "clip" not in request else pymupdf.Rect(request["clip"]) & page.rect
            if not math.isfinite(zoom) or zoom <= 0 or clip.is_empty or clip.is_infinite:
                raise ValueError("Invalid raster request")
            width, height = clip.width * zoom, clip.height * zoom
            # CMYK and its RGB display conversion may coexist during allocation.
            pixels_per_sample = 7 if cmyk else 3
            if (math.ceil(width) + 1) * (math.ceil(height) + 1) * pixels_per_sample > pixel_budget:
                raise ValueError("Page exceeds the pixel memory limit")
            matrix = pymupdf.Matrix(zoom, zoom)
            if request.get("display_list", "zoom" in request or "clip" in request):
                display = displays.get(index)
                if display is None:
                    display = page.get_displaylist()
                    if len(displays) >= 2:
                        displays.pop(next(iter(displays)))
                    displays[index] = display
                pix = display.get_pixmap(matrix=matrix, alpha=False, clip=clip, colorspace=colorspace)
            else:
                pix = page.get_pixmap(matrix=matrix, alpha=False, colorspace=colorspace, clip=clip)
            if cmyk:
                pix = pymupdf.Pixmap(pymupdf.csRGB, pix)
            pixels = pix.samples
            if len(pixels) > pixel_budget:
                raise ValueError("Page exceeds the pixel memory limit")
            header = dict(x=pix.x, y=pix.y, width=pix.width, height=pix.height,
                          zoom=zoom, size=len(pixels))
            output.write(json.dumps(header).encode() + b"\n")
            output.write(pixels)
            output.flush()
            del pixels, pix
        return 0
    except BrokenPipeError:
        return 0
    except Exception as error:
        try:
            output.write(json.dumps(dict(error=str(error))).encode() + b"\n")
            output.flush()
        except BrokenPipeError:
            pass
        return 1
    finally:
        if document is not None:
            document.close()


if __name__ == "__main__":
    sys.exit(main())
