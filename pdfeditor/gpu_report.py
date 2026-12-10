"""Build a reviewable report from renderer diagnostics without document data."""

import re
from urllib.parse import urlencode

from PyQt5.QtCore import Qt, QUrl
from PyQt5.QtGui import QDesktopServices
from PyQt5.QtWidgets import QApplication, QMessageBox

def _probe_gpu_backend():
    try:
        from ._path_packer import probe_gpu_backend
        return probe_gpu_backend()
    except (ImportError, AttributeError):
        from .d2d_backend import probe_d2d_backend
        return probe_d2d_backend()
from .i18n import localize
from .meta import APP_VERSION
from .update_service import GITHUB_REPOSITORY


def failure_diagnostic(view, page):
    if view is None or getattr(view, "_render_mode", "cpu") == "cpu":
        return None
    info = view.render_diagnostic(page)
    if info["mode"] == "fallback" or info.get("backend_failure"):
        return info
    if info["mode"] == "cpu" and info.get("reason") != "PyMuPDF":
        return info
    return None


def _public_reason(info):
    reason = info.get("backend_failure") or info.get("reason") or ""
    # Report known failure categories and codes instead of raw exception text,
    # which may contain a file path or data from the document.
    if reason == "Direct2D WARP":
        return "Direct2D is using software rendering"
    if reason.startswith("unsupported "):
        operation = re.search(
            r"\b(type ?3|CMYK|shading|blend mode|soft mask|radial start radius|font|"
            r"native MuPDF version mismatch|native scene ABI mismatch|pattern)\b", reason, re.I)
        return ("Unsupported PDF scene (" + operation.group(0) + ")"
                if operation else "Unsupported PDF scene")
    worker_exit = re.match(r"GPU scene worker exited \((-?\d{1,12})\)", reason)
    if worker_exit:
        return f"GPU scene worker exited ({worker_exit[1]})"
    code = re.search(r"\b0x[0-9a-f]{8}\b", reason, re.I)
    category = "GPU scene preparation failed" if reason.startswith("GPU scene") else "Direct2D failure"
    return f"{category} ({code.group(0)})" if code else category


def report_text(view, page, zoom, info):
    surface = getattr(view, "_d2d_surface", None)
    device = surface.info if surface is not None else _probe_gpu_backend()
    adapter = " ".join(device.adapter_name.replace("`", "").split()) or "Unavailable"
    return (
        f"Leaflet {APP_VERSION}\n"
        f"Rendering preference: {view._render_mode}\n"
        f"Reported fallback: {_public_reason(info)}\n"
        f"GPU adapter: {adapter}\n"
        f"Direct2D driver: {device.driver}\n"
        f"Page: {page + 1}\n"
        f"Zoom: {round(zoom)}%\n"
    )


def show_gpu_report(parent, report):
    dialog = QMessageBox(parent)
    dialog.setWindowTitle(localize("Report GPU fallback", "GPU 미지원 제보"))
    dialog.setTextFormat(Qt.PlainText)
    dialog.setText(localize(
        "Review the diagnostic below. GitHub issues are public and you submit the report yourself.",
        "아래 진단을 확인하세요. GitHub 이슈는 공개되며, 검토 후 직접 제출합니다."))
    dialog.setDetailedText(report)
    copy = dialog.addButton(localize("Copy diagnostics", "진단 복사"), QMessageBox.ActionRole)
    github = dialog.addButton(localize("Open GitHub", "GitHub 열기"), QMessageBox.ActionRole)
    dialog.addButton(QMessageBox.Cancel)
    dialog.exec_()
    if dialog.clickedButton() is copy:
        QApplication.clipboard().setText(report)
    elif dialog.clickedButton() is github:
        query = urlencode({"title": "GPU rendering fell back to CPU",
                           "body": "### What happened?\n\n\n### Renderer diagnostics\n\n"
                                   "```text\n" + report + "```\n"})
        QDesktopServices.openUrl(QUrl(
            f"https://github.com/{GITHUB_REPOSITORY}/issues/new?{query}"))
