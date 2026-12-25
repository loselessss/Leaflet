"""Fetch pinned offline OCR model files during build preparation, never at app startup."""
import argparse
from hashlib import sha256
import os
from pathlib import Path
import shutil
from urllib.request import urlopen

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_DIR = ROOT / "build" / "ocr-models"
BASE = "https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/onnx/"
MODELS = {
    "PP-OCRv6/det/PP-OCRv6_det_small.onnx": "090f04abcd9d9a7498bc4ebf677e4cb9bdce1fe4197ddb7e529f1ef44e1ff94f",
    "PP-OCRv4/cls/ch_ppocr_mobile_v2.0_cls_mobile.onnx": "e47acedf663230f8863ff1ab0e64dd2d82b838fceb5957146dab185a89d6215c",
    "PP-OCRv5/rec/korean_PP-OCRv5_rec_mobile.onnx": "cd6e2ea50f6943ca7271eb8c56a877a5a90720b7047fe9c41a2e541a25773c9b",
}


def _local_candidates():
    candidates = []
    if os.environ.get("RAPIDOCR_MODEL_DIR"):
        candidates.append(Path(os.environ["RAPIDOCR_MODEL_DIR"]))
    candidates.append(ROOT / "native" / "bin" / "qt_shell" / "ocr" / "models")
    local_app = os.environ.get("LOCALAPPDATA")
    if local_app:
        candidates.append(Path(local_app) / "sPDF" / "models")
    try:
        import rapidocr
        candidates.append(Path(rapidocr.__file__).parent / "models")
    except Exception:
        pass
    return candidates


def verify_model(path, expected_sha256):
    digest = sha256(path.read_bytes()).hexdigest()
    if digest != expected_sha256:
        raise ValueError(f"Unexpected model checksum for {path}: {digest} != {expected_sha256}")


def prepare(directory=None):
    target = Path(directory or os.environ.get("RAPIDOCR_MODEL_DIR") or DEFAULT_DIR)
    target.mkdir(parents=True, exist_ok=True)
    candidates = _local_candidates()
    for relative, expected in MODELS.items():
        name = Path(relative).name
        dest = target / name
        if dest.is_file():
            verify_model(dest, expected)
            continue
        local = next((c / name for c in candidates if (c / name).is_file()), None)
        if local is not None and local.resolve() != dest.resolve():
            verify_model(local, expected)
            shutil.copy2(local, dest)
            continue
        with urlopen(BASE + relative, timeout=120) as response:
            data = response.read(64 * 1024 * 1024)
        if sha256(data).hexdigest() != expected:
            raise ValueError(f"Unexpected download checksum: {relative}")
        with dest.open("xb") as output:
            output.write(data)
    return target


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", nargs="?", type=Path, default=None)
    print(prepare(parser.parse_args().directory))
