APP_NAME = "Leaflet"
APP_VERSION = "1.45.1"
RELEASE_DATE = "2027-01-01"


def qa_suffix():
    import os
    import sys
    if not getattr(sys, "frozen", False) and os.path.basename(sys.argv[0]).lower() in {
        "run.py", "run_profile.pyw"
    }:
        return f" [QA {APP_VERSION}]"
    return ""
