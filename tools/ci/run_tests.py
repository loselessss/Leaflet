"""Run the test suite with Windows Qt GUI cases isolated by process."""

import argparse
import ast
import importlib.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest


if os.name == "nt":
    import ctypes
    # Affect this test process and its children only. Native failures still
    # return a failing exit code and faulthandler trace, without a blocking
    # Windows application-error dialog on the user's desktop.
    ctypes.windll.kernel32.SetErrorMode(0x0001 | 0x0002 | 0x8000)
    os.environ.setdefault("PYTHONFAULTHANDLER", "1")


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
TESTS = ROOT / "tests"
DOCUMENT_WORKFLOW = TESTS / "test_document_workflow.py"
HAS_PYQT5 = importlib.util.find_spec("PyQt5") is not None
LEGACY_PYQT5_MODULES = {
    "test_reader_view",
    "test_reader_cjk_wheel",
    "test_background_update",
    "test_dev_profile_process",
    "test_gpu_recovery",
    "test_i18n",
    "test_pdf_pages",
    "test_thumbnail_scheduling",
}


def _requires_d2d(module, method):
    if module == "test_gpu_composite_integration":
        return "dx12" not in method and method != "test_gpu_backend_initializes_only_selected_device"
    if module == "test_gpu_image_effects":
        # D2D uses GPU ICC conversion for RGB and supports immediate clip stacks.
        return method in ("test_color_upload_inside_existing_frame_clip_is_safe",
                          "test_nondefault_rgb_profile_uses_gpu_conversion")
    # The legacy large-image test exceeds the DX12 48 MiB texture budget.
    return module == "test_d2d_backend" or method == "test_large_worker_packet_roundtrips_and_uploads_above_old_64_mib_limit"


def _run(test_name, failure_report):
    env = os.environ.copy()
    env.setdefault("PYTHONUTF8", "1")
    env.setdefault("PYTHONIOENCODING", "utf-8")
    # Backend selection is process-wide. Keep immediate D2D operations separate
    # from native DX12 tests, including when a failed method is rerun alone.
    module = test_name.split(".", 1)[0]
    if module in ("test_gpu_composite_integration", "test_gpu_budget", "test_gpu_image_effects"):
        if module == "test_gpu_image_effects" and test_name == module:
            return (_run(module + ".ImageEffectCompilerTests", failure_report) +
                    _run(module + ".ImageEffectGpuTests", failure_report))
        case = test_name.split(".")[1] if "." in test_name else (
            "CompositeIntegrationTests" if module == "test_gpu_composite_integration" else "GpuBudgetTests")
        if "," not in test_name and test_name in (module, f"{module}.{case}"):
            groups = {True: [], False: []}
            for method in _window_tests(TESTS / (module + ".py"), case):
                groups[_requires_d2d(module, method)].append(f"{module}.{case}.{method}")
            return [failure for group in groups.values() if group
                    for failure in _run(",".join(group), failure_report)]
    if _requires_d2d(module, test_name.split(",")[0].split(".")[-1]):
        env["LEAFLET_DX12_TILES"] = "0"
    env["PYTHONPATH"] = os.pathsep.join(
        filter(None, (str(TESTS), env.get("PYTHONPATH", ""))))
    failure_report.unlink(missing_ok=True)
    print("\n=== %s ===" % test_name, flush=True)
    try:
        result = subprocess.run(
            [sys.executable, str(Path(__file__).resolve()), "--single", test_name,
             str(failure_report)],
            cwd=ROOT,
            env=env,
            check=False,
            timeout=300,
        )
    except subprocess.TimeoutExpired:
        print(f"TIMEOUT: {test_name}", flush=True)
        return [test_name]
    if result.returncode == 0:
        return []
    if failure_report.is_file():
        return failure_report.read_text(encoding="utf-8").splitlines()
    # A native crash cannot write a unittest result. Retry its isolated group.
    return [test_name]


def _run_single(test_name, failure_report=None):
    """Return the unittest result without running unstable Qt DLL teardown."""
    suite = unittest.defaultTestLoader.loadTestsFromNames(test_name.split(","))
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    if failure_report is not None and not result.wasSuccessful():
        failed = result.failures + result.errors
        cases = [test for test, _ in failed] + result.unexpectedSuccesses
        names = []
        for case in cases:
            name = getattr(case, "test_case", case).id()
            if name.startswith("unittest.loader._FailedTest.") or not all(
                    part.isidentifier() for part in name.split(".")):
                names = [test_name]  # Import errors and class/module fixtures.
                break
            names.append(name)
        failure_report.write_text("\n".join(names or [test_name]), encoding="utf-8")
    sys.stdout.flush()
    sys.stderr.flush()
    os._exit(0 if result.wasSuccessful() else 1)


def _window_tests(path, case):
    tree = ast.parse(path.read_text(encoding="utf-8"))
    for node in tree.body:
        if isinstance(node, ast.ClassDef) and node.name == case:
            return sorted(
                child.name for child in node.body
                if isinstance(child, (ast.FunctionDef, ast.AsyncFunctionDef))
                and child.name.startswith("test_"))
    raise RuntimeError(f"{case} was not found")


def _imports_pyqt5_top_level(path):
    """Return True if a test module imports PyQt5 at top level."""
    tree = ast.parse(path.read_text(encoding="utf-8"))
    for node in tree.body:
        if isinstance(node, ast.Import) and any(
                alias.name == "PyQt5" or alias.name.startswith("PyQt5.")
                for alias in node.names):
            return True
        if isinstance(node, ast.ImportFrom) and node.module and (
                node.module == "PyQt5" or node.module.startswith("PyQt5.")):
            return True
    return False


def _discover(include_legacy=False):
    test_names = []
    skipped_legacy = []
    for path in sorted(TESTS.glob("test_*.py")):
        if path == DOCUMENT_WORKFLOW:
            if include_legacy and HAS_PYQT5:
                test_names.extend(
                    "test_document_workflow.DocumentWorkflowTests.%s" % method
                    for method in _window_tests(path, "DocumentWorkflowTests"))
            else:
                skipped_legacy.append("test_document_workflow.DocumentWorkflowTests")
            test_names.append("test_document_workflow.RecoveryStoreTests")
        elif path.stem == "test_embedded_mode":
            tree = ast.parse(path.read_text(encoding="utf-8"))
            for node in tree.body:
                if not isinstance(node, ast.ClassDef):
                    continue
                if node.name == "LegacyEmbeddedModeTests":
                    if include_legacy and HAS_PYQT5:
                        test_names.extend(
                            f"{path.stem}.{node.name}.{method}"
                            for method in _window_tests(path, node.name))
                    else:
                        skipped_legacy.append(f"{path.stem}.{node.name}")
                elif node.name.endswith("Tests"):
                    test_names.append(f"{path.stem}.{node.name}")
        elif not include_legacy and (
                path.stem in LEGACY_PYQT5_MODULES or _imports_pyqt5_top_level(path)):
            skipped_legacy.append(path.stem)
        else:
            test_names.append(path.stem)

    return test_names, skipped_legacy


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--only", nargs="+", metavar="TEST",
                        help="Run only the named unittest modules, classes, or methods")
    parser.add_argument("--include-legacy", action="store_true",
                        help="Include legacy PyQt5 GUI test modules")
    parser.add_argument("--list", action="store_true",
                        help="List discovered tests and skipped legacy modules without running")
    parser.add_argument("--strict-native", action="store_true",
                        help="Fail instead of skipping when compiled native binaries are missing")
    args = parser.parse_args()
    if args.strict_native:
        os.environ["LEAFLET_STRICT_NATIVE_TESTS"] = "1"
    if args.only:
        targets, skipped_legacy = list(args.only), []
    else:
        targets, skipped_legacy = _discover(include_legacy=args.include_legacy)
    if args.list:
        for name in targets:
            print(name)
        print(f"\nDiscovered: {len(targets)} active, {len(skipped_legacy)} legacy skipped",
              flush=True)
        if skipped_legacy:
            print("Legacy skipped:", ", ".join(skipped_legacy), flush=True)
        return 0
    started = time.monotonic()
    failures = []
    passed = 0
    failed_targets = 0
    with tempfile.TemporaryDirectory(prefix="leaflet-test-results-") as directory:
        report = Path(directory) / "failures.txt"
        for test_name in targets:
            target_failures = _run(test_name, report)
            if target_failures:
                failed_targets += 1
                failures.extend(target_failures)
            else:
                passed += 1
    elapsed = time.monotonic() - started
    print(f"\nSummary: {passed} passed, {len(skipped_legacy)} legacy skipped, "
          f"{failed_targets} failed ({elapsed:.1f}s)", flush=True)
    if failures:
        failed_tests = " ".join(dict.fromkeys(failures))
        print(f"Rerun failed tests:\npython -m tools.ci.run_tests --only {failed_tests}",
              flush=True)
        return 1
    return 0


if __name__ == "__main__":
    if len(sys.argv) in (3, 4) and sys.argv[1] == "--single":
        _run_single(sys.argv[2], Path(sys.argv[3]) if len(sys.argv) == 4 else None)
    raise SystemExit(main())
