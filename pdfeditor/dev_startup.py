"""Select the repository's build environment before importing GUI/native code."""
import os
from pathlib import Path
import subprocess
import sys


def ensure_project_environment(entry_script, *, windowless=False):
    """Replace a system-Python development launch with the project interpreter.

    Explorer's .pyw association can use a different Python/PyMuPDF from the one
    used to build the native SDK bridge. Packaged applications keep their own
    runtime. A source checkout without a local venv keeps the explicit caller's
    environment, whose native bridge must be built against that same SDK.
    """
    if getattr(sys, 'frozen', False):
        return
    root = Path(__file__).resolve().parents[1]
    environment = root / '.venv'
    if Path(sys.prefix).resolve() == environment.resolve():
        return
    executable = environment / 'Scripts' / ('pythonw.exe' if windowless else 'python.exe')
    if not (environment / 'pyvenv.cfg').is_file() or not executable.is_file():
        return
    child_environment = os.environ.copy()
    # Do not carry a different interpreter's prefix/import paths into the venv.
    for name in ('PYTHONHOME', 'PYTHONPATH', '__PYVENV_LAUNCHER__'):
        child_environment.pop(name, None)
    child_environment['VIRTUAL_ENV'] = str(environment)
    command = [str(executable), '-E', '-s', str(Path(entry_script).resolve()), *sys.argv[1:]]
    # Windows execve/CRT overlay is unreliable for Unicode paths. Spawn through
    # CreateProcessW and exit this lightweight bootstrap, rather than leaving a
    # second system-Python interpreter waiting alongside the GUI.
    subprocess.Popen(command, env=child_environment,
                     creationflags=(getattr(subprocess, 'CREATE_NO_WINDOW', 0) if windowless else 0))
    raise SystemExit(0)


def _inheritable_stream(stream):
    """Return a stream whose underlying OS handle can be inherited by subprocess."""
    if stream is None:
        return None
    try:
        stream.flush()
        stream.fileno()
    except (AttributeError, OSError, ValueError):
        return None
    return stream


def maybe_launch_native_qt(entry_script, *, default=False, windowless=False):
    args = sys.argv[1:]
    if not default and "--native-qt" not in args:
        return
    if any(flag in args for flag in ("--pdf-layout-worker", "--pdf-raster-worker",
                                      "--gpu-scene-worker", "--ocr-worker", "--home-preview-worker",
                                      "--session-worker")):
        return
    root = Path(entry_script).resolve().parent
    native_bin = root / "native" / "bin"
    exe = native_bin / "qt_shell" / "leaflet-qt.exe"
    if not exe.is_file():
        raise FileNotFoundError(f"Native Qt shell missing: {exe} (run native/build_qt_shell.bat)")

    import importlib.util

    env = dict(os.environ)
    if (
        env.get("QT_QPA_PLATFORM", "").lower() == "offscreen"
        and not (exe.parent / "platforms" / "qoffscreen.dll").is_file()
    ):
        env.pop("QT_QPA_PLATFORM", None)
    env.setdefault("LEAFLET_NATIVE_BIN", str(native_bin))
    env.setdefault("LEAFLET_PYTHON_EXE", str(Path(sys.executable).resolve()))
    env.setdefault("LEAFLET_REPO_ROOT", str(root))
    spec = importlib.util.find_spec("pymupdf")
    if spec and spec.origin:
        env.setdefault("LEAFLET_MUPDF_DIR", str(Path(spec.origin).parent))
    if Path(entry_script).name.lower() in {
        "run.py", "run.pyw", "run_profile.pyw", "run_cpu.py", "run_dx12.py",
    }:
        try:
            from .meta import APP_VERSION
            env.setdefault("LEAFLET_QA_VERSION", APP_VERSION)
            env.setdefault("LEAFLET_DIRECT_STORAGE", "0")
        except Exception:
            pass

    forwarded = []
    it = iter(args)
    for arg in it:
        if arg in ("--native-qt", "--qt", "--pyqt", "--legacy-pyqt"):
            continue
        if arg == "--workspace":
            arg = "--workspace=" + next(it, "reader")
        forwarded.append("--native-profile" if arg == "--profile" else arg)
    if Path(sys.executable).name.lower() == "pythonw.exe":
        env["LEAFLET_PYTHON_EXE"] = str(Path(sys.executable).with_name("python.exe"))
    if Path(entry_script).name.lower() == "run_profile.pyw":
        forwarded.append("--native-profile")
    out_stream = _inheritable_stream(sys.stdout)
    err_stream = _inheritable_stream(sys.stderr)
    if windowless and out_stream is None and err_stream is None and "--smoke" not in forwarded:
        subprocess.Popen([str(exe), *forwarded], env=env)
        raise SystemExit(0)

    completed = subprocess.run(
        [str(exe), *forwarded],
        env=env,
        stdout=out_stream,
        stderr=err_stream,
    )
    raise SystemExit(completed.returncode)
