"""Stage the pinned Windows HWPX preview engine and its original notices."""

import argparse
import hashlib
import json
from pathlib import Path, PurePosixPath
import shutil
import tempfile
from urllib.request import urlopen
from zipfile import ZipFile


VERSION = "0.9.1"
ARCHIVE = f"rhwp-v{VERSION}-windows-x86_64.zip"
SHA256 = "2214c5b07408f18417e450e6e8f44a9f0a4cd917b09839f3ec3577ba19945c9c"
URL = f"https://github.com/edwardkim/rhwp/releases/download/v{VERSION}/{ARCHIVE}"


def stage(archive, target):
    with archive.open("rb") as stream:
        if hashlib.file_digest(stream, "sha256").hexdigest() != SHA256:
            raise ValueError("rhwp release archive SHA-256 mismatch")
    target.mkdir(parents=True, exist_ok=True)
    legal = target / "rhwp-legal"
    with ZipFile(archive) as package:
        (legal / "notices").mkdir(parents=True, exist_ok=True)
        (legal / "LICENSE").write_bytes(package.read("rhwp/LICENSE"))
        for entry in package.infolist():
            path = PurePosixPath(entry.filename)
            if (entry.is_dir() or path.parts[:2] != ("rhwp", "notices")
                    or ".." in path.parts or "\\" in entry.filename):
                continue
            output = legal.joinpath(*path.parts[1:])
            output.parent.mkdir(parents=True, exist_ok=True)
            output.write_bytes(package.read(entry))
        staged = target / ".rhwp.exe.part"
        with package.open("rhwp/rhwp.exe") as source, staged.open("wb") as output:
            shutil.copyfileobj(source, output)
        staged.replace(target / "rhwp.exe")
    (legal / "UPSTREAM.txt").write_text(
        f"rhwp {VERSION}\nSource: https://github.com/edwardkim/rhwp/tree/v{VERSION}\n"
        f"Windows archive: {URL}\nSHA-256: {SHA256}\n", encoding="utf-8")
    source = {"name": "rhwp", "version": VERSION, "sha256": None,
              "url": f"https://github.com/edwardkim/rhwp/archive/refs/tags/v{VERSION}.tar.gz"}
    (legal / "source.json").write_text(json.dumps(source, indent=2) + "\n", encoding="utf-8")


def main():
    arguments = argparse.ArgumentParser()
    arguments.add_argument("--archive", type=Path)
    options = arguments.parse_args()
    target = Path(__file__).resolve().parents[2] / "native" / "bin"
    if options.archive:
        stage(options.archive, target)
    else:
        with tempfile.TemporaryDirectory(prefix="leaflet-rhwp-") as folder:
            archive = Path(folder) / ARCHIVE
            with urlopen(URL, timeout=60) as source, archive.open("wb") as output:
                shutil.copyfileobj(source, output)
            stage(archive, target)


if __name__ == "__main__":
    main()
