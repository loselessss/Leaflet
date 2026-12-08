"""Run the test suite with Windows Qt GUI cases isolated by process."""

import argparse
import ast
import os
from pathlib import Path
import subprocess
import sys
import tempfile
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


def _run(test_name, failure_report):
    env = os.environ.copy()
    env["PYTHONPATH"] = os.pathsep.join(
        filter(None, (str(TESTS), env.get("PYTHONPATH", ""))))
    failure_report.unlink(missing_ok=True)
    print("\n=== %s ===" % test_name, flush=True)
    result = subprocess.run(
        [sys.executable, str(Path(__file__).resolve()), "--single", test_name,
         str(failure_report)],
        cwd=ROOT,
        env=env,
        check=False,
    )
    if result.returncode == 0:
        return []
    if failure_report.is_file():
        return failure_report.read_text(encoding="utf-8").splitlines()
    # A native crash cannot write a unittest result. Retry its isolated group.
    return [test_name]


def _run_single(test_name, failure_report=None):
    """Return the unittest result without running unstable Qt DLL teardown."""
    suite = unittest.defaultTestLoader.loadTestsFromName(test_name)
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


def _discover():
    test_names = []
    for path in sorted(TESTS.glob("test_*.py")):
        if path == DOCUMENT_WORKFLOW:
            test_names.extend(
                "test_document_workflow.DocumentWorkflowTests.%s" % method
                for method in _window_tests(path, "DocumentWorkflowTests"))
            test_names.append("test_document_workflow.RecoveryStoreTests")
        elif path.stem == "test_embedded_mode":
            test_names.extend(
                f"{path.stem}.EmbeddedModeTests.{method}"
                for method in _window_tests(path, "EmbeddedModeTests"))
        else:
            test_names.append(path.stem)

    return test_names


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--only", nargs="+", metavar="TEST",
                        help="Run only the named unittest modules, classes, or methods")
    args = parser.parse_args()
    failures = []
    with tempfile.TemporaryDirectory(prefix="leaflet-test-results-") as directory:
        report = Path(directory) / "failures.txt"
        for test_name in args.only or _discover():
            failures.extend(_run(test_name, report))
    if failures:
        failed_tests = " ".join(dict.fromkeys(failures))
        print(f"\nRerun failed tests:\npython -m tools.ci.run_tests --only {failed_tests}",
              flush=True)
        return 1
    return 0


if __name__ == "__main__":
    if len(sys.argv) in (3, 4) and sys.argv[1] == "--single":
        _run_single(sys.argv[2], Path(sys.argv[3]) if len(sys.argv) == 4 else None)
    raise SystemExit(main())
