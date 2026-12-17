APP_NAME = "Leaflet"
APP_VERSION = "1.41.5"
RELEASE_DATE = "2026-12-17"


def qa_suffix():
    import os
    import sys
    if not getattr(sys, "frozen", False) and os.path.basename(sys.argv[0]).lower() in {
        "run.py", "run.pyw", "run_profile.pyw", "run_cpu.py", "run_dx12.py"
    }:
        return f" [QA {APP_VERSION}]"
    return ""
