"""Stage the pinned Windows HWPX preview engine and its original notices."""

import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import shutil
import subprocess
import tarfile
import tempfile
from urllib.request import urlopen
from zipfile import ZipFile


VERSION = "0.9.1"
ARCHIVE = f"rhwp-v{VERSION}-windows-x86_64.zip"
SHA256 = "2214c5b07408f18417e450e6e8f44a9f0a4cd917b09839f3ec3577ba19945c9c"
URL = f"https://github.com/edwardkim/rhwp/releases/download/v{VERSION}/{ARCHIVE}"

CRATE_FILENAME = f"rhwp-{VERSION}.crate"
CRATE_SHA256 = "d97b7c0c1c602dd5cf25907c3dd2db753c78c381cecb129f26b828e349e4a5d0"
CRATE_URL = f"https://crates.io/api/v1/crates/rhwp/{VERSION}/download"
SLIM_FEATURES = ("wasm-api",)

_VCVARS_CANDIDATES = (
    Path(r"C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"),
    Path(r"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"),
    Path(r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"),
    Path(r"C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"),
    Path(r"C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"),
)


def _expected_slim_profile():
    return {
        "version": VERSION,
        "mode": "slim",
        "source_sha256": CRATE_SHA256,
        "features": list(SLIM_FEATURES),
    }


def is_slim_staged(target):
    exe = target / "rhwp.exe"
    profile_path = target / "rhwp-legal" / "build-profile.json"
    if not exe.is_file() or not profile_path.is_file():
        return False
    try:
        return json.loads(profile_path.read_text(encoding="utf-8")) == _expected_slim_profile()
    except (OSError, ValueError):
        return False


def _find_rust_toolchain(root):
    local_root = root / "tmp" / "rust-path-toolchain"
    local_cargo = local_root / "cargo" / "bin" / "cargo.exe"
    env = dict(os.environ)
    if local_cargo.is_file():
        cargo = str(local_cargo)
        env.setdefault("CARGO_HOME", str(local_root / "cargo"))
        env.setdefault("RUSTUP_HOME", str(local_root / "rustup"))
        env["PATH"] = str(local_cargo.parent) + os.pathsep + env.get("PATH", "")
    else:
        cargo = shutil.which("cargo")
        if cargo is None:
            raise RuntimeError("Install Rust (MSVC x64) or stage tmp/rust-path-toolchain first")
    env["RUSTUP_TOOLCHAIN"] = env.get("RUSTUP_TOOLCHAIN") or "stable"
    return cargo, env


def _vcvars64():
    for candidate in _VCVARS_CANDIDATES:
        if candidate.is_file():
            return str(candidate)
    vswhere = Path(r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe")
    if vswhere.is_file():
        installation = subprocess.check_output(
            [
                str(vswhere), "-latest", "-products", "*",
                "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                "-property", "installationPath",
            ],
            text=True,
        ).strip()
        if installation:
            candidate = Path(installation) / "VC" / "Auxiliary" / "Build" / "vcvars64.bat"
            if candidate.is_file():
                return str(candidate)
    return None


def _run_cargo(cargo, args, *, env):
    build_env = dict(env)
    build_env.update({
        "CARGO_PROFILE_RELEASE_OPT_LEVEL": "z",
        "CARGO_PROFILE_RELEASE_LTO": "true",
        "CARGO_PROFILE_RELEASE_CODEGEN_UNITS": "1",
        "CARGO_PROFILE_RELEASE_STRIP": "symbols",
        "CARGO_PROFILE_RELEASE_PANIC": "abort",
    })
    if os.name == "nt" and shutil.which("link.exe", path=build_env.get("PATH")) is None:
        vcvars = _vcvars64()
        if vcvars:
            command = subprocess.list2cmdline([cargo, *args])
            with tempfile.TemporaryDirectory(prefix="leaflet-rhwp-env-") as folder:
                recipe = Path(folder) / "build_rhwp.cmd"
                recipe.write_text(
                    '@echo off\n'
                    f'call "{vcvars}" >nul\n'
                    'if errorlevel 1 exit /b 1\n'
                    f'{command}\n',
                    encoding="utf-8",
                )
                subprocess.run(["cmd", "/d", "/c", str(recipe)], env=build_env, check=True)
            return
    subprocess.run([cargo, *args], env=build_env, check=True)


def _stage_slim_legal(source_root, legal):
    staging = legal.with_name(".rhwp-legal.staging")
    if staging.exists():
        shutil.rmtree(staging)
    notices = staging / "notices"
    notices.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source_root / "LICENSE", staging / "LICENSE")
    shutil.copy2(
        source_root / "THIRD_PARTY_LICENSES.md",
        notices / "THIRD_PARTY_LICENSES.md",
    )
    font_licenses = source_root / "assets" / "fonts" / "licenses"
    if font_licenses.is_dir():
        shutil.copytree(font_licenses, notices / "assets" / "fonts" / "licenses")
    manifest_lmm = source_root / "assets" / "fonts" / "MANIFEST-RHWP-LMM-VariableOutline.txt"
    if manifest_lmm.is_file():
        target_manifest = notices / "assets" / "fonts" / manifest_lmm.name
        target_manifest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(manifest_lmm, target_manifest)
    font_metrics = source_root / "data" / "font-metrics" / "nimbus-roman"
    if font_metrics.is_dir():
        shutil.copytree(font_metrics, notices / "data" / "font-metrics" / "nimbus-roman")
    (staging / "UPSTREAM.txt").write_text(
        f"rhwp {VERSION} (slim build)\n"
        f"Source: https://github.com/edwardkim/rhwp/tree/v{VERSION}\n"
        f"Crate archive: {CRATE_URL}\n"
        f"SHA-256: {CRATE_SHA256}\n"
        f"Build flags: --no-default-features --features {','.join(SLIM_FEATURES)} --bin rhwp\n",
        encoding="utf-8",
    )
    source = {
        "name": "rhwp",
        "version": VERSION,
        "sha256": CRATE_SHA256,
        "url": CRATE_URL,
    }
    (staging / "source.json").write_text(
        json.dumps(source, indent=2) + "\n", encoding="utf-8"
    )
    (staging / "build-profile.json").write_text(
        json.dumps(_expected_slim_profile(), indent=2) + "\n", encoding="utf-8"
    )
    if legal.exists():
        shutil.rmtree(legal)
    staging.replace(legal)


def stage_slim(source_archive, target, *, root=None):
    root = Path(root or Path(__file__).resolve().parents[2])
    with source_archive.open("rb") as stream:
        if hashlib.file_digest(stream, "sha256").hexdigest() != CRATE_SHA256:
            raise ValueError("rhwp crate archive SHA-256 mismatch")

    source_dir = root / "build" / "rhwp-src"
    source_dir.mkdir(parents=True, exist_ok=True)
    crate_root = source_dir / f"rhwp-{VERSION}"
    marker = crate_root / ".leaflet-crate-sha256"
    if not (marker.is_file() and marker.read_text(encoding="utf-8").strip() == CRATE_SHA256
            and (crate_root / "Cargo.toml").is_file()):
        if not (crate_root / "Cargo.toml").is_file():
            with tarfile.open(source_archive, "r:gz") as archive:
                archive.extractall(source_dir, filter="data")
        marker.write_text(CRATE_SHA256 + "\n", encoding="utf-8")

    cargo, env = _find_rust_toolchain(root)
    manifest = crate_root / "Cargo.toml"
    target_dir = root / "build" / "rhwp-slim-target"
    args = [
        "build", "--release", "--locked",
        "--manifest-path", str(manifest),
        "--target-dir", str(target_dir),
        "--no-default-features",
        "--features", ",".join(SLIM_FEATURES),
        "--bin", "rhwp",
    ]
    _run_cargo(cargo, args, env=env)

    built_exe = target_dir / "release" / "rhwp.exe"
    if not built_exe.is_file():
        raise FileNotFoundError(f"Built slim binary missing: {built_exe}")

    target.mkdir(parents=True, exist_ok=True)
    staged = target / ".rhwp.exe.part"
    shutil.copy2(built_exe, staged)
    staged.replace(target / "rhwp.exe")
    _stage_slim_legal(crate_root, target / "rhwp-legal")


def stage(archive, target):
    with archive.open("rb") as stream:
        if hashlib.file_digest(stream, "sha256").hexdigest() != SHA256:
            raise ValueError("rhwp release archive SHA-256 mismatch")
    target.mkdir(parents=True, exist_ok=True)
    legal = target / "rhwp-legal"
    if legal.exists():
        shutil.rmtree(legal)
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
    arguments.add_argument("--archive", type=Path, help="Stage a local prebuilt Windows zip archive.")
    arguments.add_argument("--prebuilt", action="store_true", help="Download and stage the prebuilt Windows zip.")
    arguments.add_argument("--source-archive", type=Path, help="Build slim rhwp.exe from a local .crate archive.")
    arguments.add_argument("--force", action="store_true", help="Rebuild slim rhwp.exe even if already staged.")
    options = arguments.parse_args()
    root = Path(__file__).resolve().parents[2]
    target = root / "native" / "bin"

    if options.archive:
        stage(options.archive, target)
        return
    if options.prebuilt:
        with tempfile.TemporaryDirectory(prefix="leaflet-rhwp-") as folder:
            archive = Path(folder) / ARCHIVE
            with urlopen(URL, timeout=60) as source, archive.open("wb") as output:
                shutil.copyfileobj(source, output)
            stage(archive, target)
        return

    if not options.force and is_slim_staged(target):
        return

    if options.source_archive:
        stage_slim(options.source_archive, target, root=root)
        return

    cached = root / "build" / "rhwp-src" / CRATE_FILENAME
    if cached.is_file():
        with cached.open("rb") as stream:
            if hashlib.file_digest(stream, "sha256").hexdigest() == CRATE_SHA256:
                stage_slim(cached, target, root=root)
                return

    with tempfile.TemporaryDirectory(prefix="leaflet-rhwp-") as folder:
        archive = Path(folder) / CRATE_FILENAME
        with urlopen(CRATE_URL, timeout=60) as source, archive.open("wb") as output:
            shutil.copyfileobj(source, output)
        stage_slim(archive, target, root=root)


if __name__ == "__main__":
    main()
