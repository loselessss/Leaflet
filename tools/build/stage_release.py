"""Stage a pure-native Windows dist/Leaflet bundle without PyInstaller."""
import argparse
import os
from pathlib import Path
import shutil
import tempfile

from tools.build.build_legal import write_legal_bundle
from tools.build.prepare_ocr_models import MODELS as OCR_MODEL_CHECKSUMS, verify_model

ROOT = Path(__file__).resolve().parents[2]
QT_PLUGIN_DIRS = (
    "platforms", "styles", "generic", "imageformats",
    "iconengines", "networkinformation", "tls",
)
MSVC_REQUIRED_DLLS = ("msvcp140.dll", "vcruntime140.dll", "vcruntime140_1.dll")
MSVC_OPTIONAL_DLLS = ("msvcp140_1.dll", "msvcp140_2.dll", "concrt140.dll")
ICON_FILES = (
    "spdf.ico", "spdf_doc.ico", "leaflet_ai.ico",
    "leaflet_eps.ico", "leaflet_hwp.ico", "leaflet_hwpx.ico",
    "leaflet_epub.ico",
)
NATIVE_REQUIRED = (
    "spdf_d2d_renderer.dll",
    "leaflet_mupdf_path.dll",
    "leaflet_pdf_thumbnail.dll",
    "leaflet-gpu-scene-worker.exe",
    "rhwp.exe",
)
DX12_OPTIONAL = (
    "leaflet_dx12_experiment.dll",
    "dstorage.dll",
    "dstoragecore.dll",
    "DirectStorage-LICENSE.txt",
    "DirectStorage-NOTICES.txt",
)


def _find_file(filename, dirs):
    for d in dirs:
        if not d:
            continue
        candidate = Path(d) / filename
        if candidate.is_file():
            return candidate
    return None


def _copy_msvc_runtimes(dest_dir, runtime_dir=None, *, include_optional=False):
    directory = Path(runtime_dir) if runtime_dir else Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32"
    for name in MSVC_REQUIRED_DLLS:
        src = directory / name
        if not src.is_file():
            raise FileNotFoundError(f"Missing required Visual C++ runtime DLL: {src}")
        shutil.copy2(src, dest_dir / name)
    if include_optional:
        for name in MSVC_OPTIONAL_DLLS:
            src = directory / name
            if src.is_file():
                shutil.copy2(src, dest_dir / name)


def _resolve_mupdf_dll(qt_dir, root):
    candidates = [
        qt_dir,
        os.environ.get("LEAFLET_MUPDF_DIR"),
        root / "native" / "bin",
    ]
    try:
        import pymupdf
        candidates.append(Path(pymupdf.__file__).parent)
    except Exception:
        pass
    found = _find_file("mupdfcpp64.dll", candidates)
    if found is None:
        raise FileNotFoundError("mupdfcpp64.dll not found; run native/build_qt_shell.bat or set LEAFLET_MUPDF_DIR")
    return found


def _resolve_ort_dir(qt_dir):
    candidates = [
        qt_dir / "ocr",
        os.environ.get("LEAFLET_ORT_DIR"),
    ]
    try:
        import onnxruntime
        candidates.append(Path(onnxruntime.__file__).parent / "capi")
    except Exception:
        pass
    found = _find_file("onnxruntime.dll", candidates)
    if found is None:
        raise FileNotFoundError("onnxruntime.dll not found; run native/build_qt_shell.bat or set LEAFLET_ORT_DIR")
    return found.parent


def _resolve_model_dir(qt_dir, root):
    candidates = [
        os.environ.get("RAPIDOCR_MODEL_DIR"),
        root / "build" / "ocr-models",
        qt_dir / "ocr" / "models",
    ]
    local_app = os.environ.get("LOCALAPPDATA")
    if local_app:
        candidates.append(Path(local_app) / "sPDF" / "models")
    try:
        import rapidocr
        candidates.append(Path(rapidocr.__file__).parent / "models")
    except Exception:
        pass
    for name in (Path(rel).name for rel in OCR_MODEL_CHECKSUMS):
        if _find_file(name, candidates) is None:
            raise FileNotFoundError(
                f"Offline OCR model missing: {name}. Run python -m tools.build.prepare_ocr_models")
    return candidates


def stage_release(
    *,
    root=ROOT,
    output_root=None,
    qt_dir=None,
    native_bin=None,
    runtime_dir=None,
    legal_writer=write_legal_bundle,
):
    root = Path(root).resolve()
    qt_dir = Path(qt_dir or root / "native" / "bin" / "qt_shell").resolve()
    native_bin = Path(native_bin or root / "native" / "bin").resolve()
    output_root = Path(output_root or root / "dist").resolve()
    target = output_root / "Leaflet"
    legacy_ocr = output_root / "Leaflet-ocr"

    for required in (
        qt_dir / "leaflet-qt.exe",
        qt_dir / "leaflet-editor.exe",
        qt_dir / "ocr" / "leaflet-ocr.exe",
        qt_dir / "Qt6Core.dll",
        qt_dir / "Qt6Widgets.dll",
    ):
        if not required.is_file():
            raise FileNotFoundError(f"Missing native Qt build output: {required}. Run native/build_qt_shell.bat first.")

    for name in NATIVE_REQUIRED:
        if not (native_bin / name).is_file():
            raise FileNotFoundError(f"Missing native backend binary: {native_bin / name}")

    mupdf_dll = _resolve_mupdf_dll(qt_dir, root)
    ort_dir = _resolve_ort_dir(qt_dir)
    model_dirs = _resolve_model_dir(qt_dir, root)

    output_root.mkdir(parents=True, exist_ok=True)
    if target.exists():
        shutil.rmtree(target)
    if legacy_ocr.exists():
        shutil.rmtree(legacy_ocr)
    target.mkdir(parents=True)

    # 1. Top-level GUI, editor worker, shared MuPDF, Qt 6 DLLs, plugins, MSVC runtime.
    shutil.copy2(qt_dir / "leaflet-qt.exe", target / "Leaflet.exe")
    shutil.copy2(qt_dir / "leaflet-editor.exe", target / "leaflet-editor.exe")
    shutil.copy2(mupdf_dll, target / "mupdfcpp64.dll")
    for item in qt_dir.iterdir():
        if item.is_file() and item.suffix.lower() == ".dll" and item.name.lower() != "mupdfcpp64.dll":
            shutil.copy2(item, target / item.name)
        elif item.is_dir() and item.name in QT_PLUGIN_DIRS:
            shutil.copytree(item, target / item.name, dirs_exist_ok=True)
    _copy_msvc_runtimes(target, runtime_dir, include_optional=True)

    # 2. Isolated native OCR worker (shares ../Qt6Core.dll and ../mupdfcpp64.dll from parent directory).
    ocr_dir = target / "ocr"
    ocr_models_dir = ocr_dir / "models"
    ocr_models_dir.mkdir(parents=True)
    shutil.copy2(qt_dir / "ocr" / "leaflet-ocr.exe", ocr_dir / "leaflet-ocr.exe")
    shutil.copy2(ort_dir / "onnxruntime.dll", ocr_dir / "onnxruntime.dll")
    shared_provider = ort_dir / "onnxruntime_providers_shared.dll"
    if shared_provider.is_file():
        shutil.copy2(shared_provider, ocr_dir / "onnxruntime_providers_shared.dll")
    _copy_msvc_runtimes(ocr_dir, runtime_dir, include_optional=False)

    for relative, expected_sha in OCR_MODEL_CHECKSUMS.items():
        name = Path(relative).name
        src_model = _find_file(name, model_dirs)
        if src_model is None:
            raise FileNotFoundError(f"Offline OCR model missing: {name}")
        verify_model(src_model, expected_sha)
        shutil.copy2(src_model, ocr_models_dir / name)

    # 3. Native renderer, path bridge, thumbnail handler, GPU worker, HWPX engine.
    internal = target / "_internal"
    native_dest = internal / "native"
    native_dest.mkdir(parents=True)
    for name in NATIVE_REQUIRED:
        shutil.copy2(native_bin / name, native_dest / name)
    if (native_bin / "leaflet_dx12_experiment.dll").is_file():
        shutil.copy2(native_bin / "leaflet_dx12_experiment.dll", native_dest / "leaflet_dx12_experiment.dll")
        if all((native_bin / name).is_file() for name in DX12_OPTIONAL[1:]):
            for name in DX12_OPTIONAL[1:]:
                shutil.copy2(native_bin / name, native_dest / name)
    _copy_msvc_runtimes(native_dest, runtime_dir, include_optional=False)

    # 4. Translation catalogs, icons, and legal notices.
    catalogs_src = root / "pdfeditor" / "catalogs"
    if catalogs_src.is_dir():
        qm_files = list(catalogs_src.glob("leaflet_*.qm"))
        if qm_files:
            qm_dest = internal / "pdfeditor" / "catalogs"
            qm_dest.mkdir(parents=True)
            for qm in qm_files:
                shutil.copy2(qm, qm_dest / qm.name)

    assets_dest = internal / "assets"
    assets_dest.mkdir(parents=True)
    for name in ICON_FILES:
        src = root / "assets" / name
        if src.is_file():
            shutil.copy2(src, assets_dest / name)

    license_sources = (
        ("LICENSE", ("LICENSE",)),
        ("LICENSES.md", ("licenses/LICENSES.md", "LICENSES.md")),
        ("SOURCE_CODE.md", ("docs/development/SOURCE_CODE.md", "SOURCE_CODE.md")),
    )
    for dest_name, candidates in license_sources:
        for rel in candidates:
            src = root.joinpath(*rel.split("/"))
            if src.is_file():
                shutil.copy2(src, internal / dest_name)
                break
    licenses_dir = root / "licenses"
    if licenses_dir.is_dir():
        dest_licenses = internal / "licenses"
        dest_licenses.mkdir(parents=True, exist_ok=True)
        for item in licenses_dir.iterdir():
            if item.is_file() and item.name != "LICENSES.md":
                shutil.copy2(item, dest_licenses / item.name)

    with tempfile.TemporaryDirectory(prefix="leaflet-legal-") as tmp:
        legal_dir = Path(tmp) / "third-party"
        legal_writer(legal_dir, root=root)
        shutil.copytree(legal_dir, internal / "third-party")

    return target


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=ROOT / "dist")
    args = parser.parse_args()
    out = stage_release(output_root=args.output)
    total_mib = sum(p.stat().st_size for p in out.rglob("*") if p.is_file()) / (1024 * 1024)
    print(f"Staged pure-native release: {out} ({total_mib:.1f} MiB)")


if __name__ == "__main__":
    main()
