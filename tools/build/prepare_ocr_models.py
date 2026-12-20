"""Fetch pinned model files only during build preparation, never at app startup."""
from hashlib import sha256
from pathlib import Path
from urllib.request import urlopen

import rapidocr

BASE = "https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/onnx/"
MODELS = {
    "PP-OCRv6/det/PP-OCRv6_det_small.onnx": "090f04abcd9d9a7498bc4ebf677e4cb9bdce1fe4197ddb7e529f1ef44e1ff94f",
    "PP-OCRv4/cls/ch_ppocr_mobile_v2.0_cls_mobile.onnx": "e47acedf663230f8863ff1ab0e64dd2d82b838fceb5957146dab185a89d6215c",
    "PP-OCRv5/rec/korean_PP-OCRv5_rec_mobile.onnx": "cd6e2ea50f6943ca7271eb8c56a877a5a90720b7047fe9c41a2e541a25773c9b",
}


def prepare(directory):
    directory.mkdir(parents=True, exist_ok=True)
    for relative, expected in MODELS.items():
        dest = directory / Path(relative).name
        if dest.is_file():
            if sha256(dest.read_bytes()).hexdigest() != expected:
                raise ValueError(f"Unexpected model checksum: {dest}")
            continue
        with urlopen(BASE + relative, timeout=120) as response:
            data = response.read(64 * 1024 * 1024)
        if sha256(data).hexdigest() != expected:
            raise ValueError(f"Unexpected download checksum: {relative}")
        with dest.open("xb") as output:
            output.write(data)


if __name__ == "__main__":
    prepare(Path(rapidocr.__file__).parent / "models")
