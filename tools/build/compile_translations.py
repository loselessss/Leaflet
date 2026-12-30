"""Rebuild Leaflet Qt catalogs with Qt Linguist's lrelease."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory


CATALOGS = Path(__file__).resolve().parents[2] / "pdfeditor" / "catalogs"


def _lrelease():
    roots = sorted(
        (CATALOGS.parents[1] / "build/qt-sdk").glob("6.*/msvc2022_64"),
        key=lambda path: tuple(int(part) for part in path.parent.name.split(".")),
        reverse=True,
    )
    if os.environ.get("LEAFLET_QT_DIR"):
        roots.insert(0, Path(os.environ["LEAFLET_QT_DIR"]))
    for root in roots:
        exe = root / "bin/lrelease.exe"
        if exe.is_file():
            return str(exe)
    exe = shutil.which("lrelease")
    if not exe:
        raise RuntimeError("Qt lrelease missing. Set LEAFLET_QT_DIR to the Qt 6 SDK.")
    return exe


def compile_catalogs(*, changed_only=False, directory=CATALOGS, lrelease=None):
    sources = sorted(directory.glob("leaflet_*.ts"))
    for code in ("en", "ko"):
        if directory / f"leaflet_{code}.ts" not in sources:
            raise FileNotFoundError(f"Missing Leaflet translation source: {code}")
    pending = []
    for source in sources:
        target = source.with_suffix(".qm")
        if changed_only and target.is_file():
            info = target.stat()
            if info.st_size and info.st_mtime_ns >= source.stat().st_mtime_ns:
                continue
        pending.append(source)
    if not pending:
        return
    compiler = lrelease or _lrelease()
    # Keep the last usable catalogs intact if a translator introduced invalid XML.
    with TemporaryDirectory(dir=directory) as staging:
        for source in pending:
            output = Path(staging) / source.with_suffix(".qm").name
            subprocess.run([compiler, "-nounfinished", str(source), "-qm", str(output)],
                           check=True, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        for source in pending:
            target = source.with_suffix(".qm")
            (Path(staging) / target.name).replace(target)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lrelease")
    parser.add_argument("--changed-only", action="store_true")
    args = parser.parse_args()
    compile_catalogs(changed_only=args.changed_only, lrelease=args.lrelease)


if __name__ == "__main__":
    main()
