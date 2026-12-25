"""Repair Ninja's msvc_deps_prefix on localized Windows MSVC toolchains.

On Korean Windows without the English MSVC language pack, cl.exe emits
/showIncludes lines prefixed with CP949/UTF-8 localized text while CMake can
write a mojibake prefix into CMakeFiles/rules.ninja. This prevents Ninja from
recording header dependencies in .ninja_deps and floods build output.
"""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

_DRIVE_PATH_RE = re.compile(rb"[A-Za-z]:[\\/]")
_PREFIX_LINE_RE = re.compile(rb"^([ \t]*msvc_deps_prefix[ \t]*=)[^\r\n]*(\r?\n?)", re.MULTILINE)


def extract_showincludes_prefix(output_bytes):
    """Extract the raw /showIncludes prefix bytes preceding the included path."""
    for raw_line in output_bytes.splitlines():
        if b"stddef.h" not in raw_line.lower():
            continue
        match = _DRIVE_PATH_RE.search(raw_line)
        if match and match.start() > 0:
            prefix = raw_line[:match.start()]
            return prefix.rstrip(b" ") + b" "
    return None


def detect_cl_showincludes_prefix(cl_exe="cl.exe"):
    """Run a tiny /showIncludes probe with cl.exe and return exact prefix bytes."""
    with tempfile.TemporaryDirectory(prefix="leaflet-cl-probe-") as tmp:
        probe = Path(tmp) / "probe.cpp"
        probe.write_text("#include <stddef.h>\n", encoding="ascii")
        result = subprocess.run(
            [cl_exe, "/nologo", "/showIncludes", "/Zs", str(probe)],
            capture_output=True,
            check=False,
            timeout=30,
        )
    prefix = extract_showincludes_prefix(result.stdout + b"\n" + result.stderr)
    if not prefix:
        raise RuntimeError("Could not detect cl.exe /showIncludes prefix")
    return prefix


def patch_rules_ninja(rules_path, prefix_bytes):
    """Update msvc_deps_prefix in rules.ninja using raw bytes (no re-encoding)."""
    rules_path = Path(rules_path)
    original = rules_path.read_bytes()
    updated, count = _PREFIX_LINE_RE.subn(
        lambda m: m.group(1) + b" " + prefix_bytes.rstrip(b" ") + b" " + m.group(2),
        original,
        count=1,
    )
    if count == 0:
        return False
    if updated == original:
        return False
    rules_path.write_bytes(updated)
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("rules_ninja", type=Path)
    parser.add_argument("--cl", default="cl.exe")
    args = parser.parse_args()
    if not args.rules_ninja.is_file():
        return 0
    prefix = detect_cl_showincludes_prefix(args.cl)
    changed = patch_rules_ninja(args.rules_ninja, prefix)
    state = "updated" if changed else "already matching"
    print(f"Ninja msvc_deps_prefix {state}: {len(prefix)} bytes")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
