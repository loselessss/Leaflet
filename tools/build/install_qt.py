"""Install the pinned Qt 6 MSVC SDK using aqtinstall.

Qt 6.12+ splits Windows MSVC packages into per-compiler subdirectories
(for example ``qt6_6121/qt6_6121_msvc2022_64/``), which aqtinstall 3.3.0 does
not map automatically. This wrapper applies an in-memory compatibility shim
and restricts downloaded archives to the modules Leaflet actually uses.
"""

import argparse
from pathlib import Path
import sys

QT_VERSION = "6.12.1"
QT_ARCH = "win64_msvc2022_64"
QT_HOST = "windows"
QT_TARGET = "desktop"
QT_ARCHIVES = ("qtbase", "qtsvg", "qttools")


def _parse_version(version):
    parts = tuple(int(part) for part in version.split("."))
    if len(parts) != 3:
        raise ValueError(f"Expected x.y.z Qt version, got: {version!r}")
    return parts


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--version", default=QT_VERSION)
    parser.add_argument("--arch", default=QT_ARCH)
    parser.add_argument("-O", "--outputdir", type=Path, default=Path("build/qt-sdk"))
    parser.add_argument(
        "--archives",
        nargs="+",
        default=list(QT_ARCHIVES),
        help="Qt archive components to install (default: qtbase qtsvg qttools).",
    )
    args = parser.parse_args(argv)

    version_tuple = _parse_version(args.version)

    import aqt
    import aqt.metadata as metadata

    orig_ext = metadata.QtRepoProperty.extension_for_arch

    def _extension_for_arch(arch, is_version_ge_6):
        if version_tuple >= (6, 12, 0) and arch == "win64_msvc2022_64" and is_version_ge_6:
            return "msvc2022_64"
        return orig_ext(arch, is_version_ge_6)

    metadata.QtRepoProperty.extension_for_arch = staticmethod(_extension_for_arch)
    sys.argv = [
        "aqt",
        "install-qt",
        QT_HOST,
        QT_TARGET,
        args.version,
        args.arch,
        "-O",
        str(args.outputdir),
        "--archives",
        *args.archives,
    ]
    return int(aqt.main() or 0)


if __name__ == "__main__":
    raise SystemExit(main())
