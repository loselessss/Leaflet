"""Offline license texts and an explicit, version-matched source link."""

from html import escape
from pathlib import Path

from PyQt5.QtWidgets import (
    QDialog, QDialogButtonBox, QTabWidget, QTextBrowser, QVBoxLayout,
)

from .i18n import localize, tr
from .icons import fluent_icon
from .meta import APP_NAME, APP_VERSION
from .paths import resource


def source_url():
    return "https://github.com/loselessss/Leaflet/releases/tag/v" + APP_VERSION


def summary_html():
    return localize("<h2>{name} {version}</h2><p>Copyright (c) 2026 loselessss and contributors.</p><p>Leaflet's original source code is licensed under the <b>MIT License</b>.</p><p>WITHOUT ANY WARRANTY, including merchantability or fitness for a particular purpose. Read the full license in the MIT tab.</p><p><a href='{url}'>Source code for this version</a>: download the source ZIP and dependency source guide from Assets, bundled in the release files ZIP for newer releases.</p><p>Third-party components keep their own licenses. Builds using AGPL PyMuPDF and GPL PyQt5 are not distributed under MIT terms alone.</p>", context='license_dialog').format(name=escape(APP_NAME), version=escape(APP_VERSION), url=source_url())


class LicenseDialog(QDialog):
    def __init__(self, parent=None):
        super().__init__(parent)
        self.setWindowTitle(tr("오픈소스 라이선스"))
        self.resize(760, 580)
        layout = QVBoxLayout(self)
        self.tabs = QTabWidget(self)
        layout.addWidget(self.tabs)
        summary = QTextBrowser(self)
        summary.setOpenExternalLinks(True)  # Only an explicit click opens a URL.
        summary.setHtml(summary_html())
        self.tabs.addTab(summary, localize('License / Source code', context='license_dialog'))
        for label, candidates in (
            ("MIT", ("LICENSE",)),
            (localize('Third-party notices', context='license_dialog'), ("LICENSES.md", "licenses/LICENSES.md")),
            ("AGPL v3", ("licenses/AGPL-3.0.txt",)),
            ("GPL v3", ("licenses/GPL-3.0.txt",)),
            ("LGPL v3", ("licenses/LGPL-3.0.txt",)),
            ("Apache 2.0", ("licenses/Apache-2.0.txt",)),
            (localize('Source guide', context='license_dialog'), ("SOURCE_CODE.md", "docs/development/SOURCE_CODE.md")),
        ):
            browser = QTextBrowser(self)
            # Plain text keeps local license documents offline and inert.
            content = None
            for relative in candidates:
                try:
                    content = Path(resource(*relative.split("/"))).read_text(encoding="utf-8")
                    break
                except OSError:
                    continue
            if content is None:
                content = localize('License file is missing: ', context='license_dialog') + candidates[0]
            browser.setPlainText(content)
            self.tabs.addTab(browser, label)
        self.tabs.setUsesScrollButtons(True)
        buttons = QDialogButtonBox(QDialogButtonBox.Close, parent=self)
        buttons.button(QDialogButtonBox.Close).setText(localize('Close', context='license_dialog'))
        buttons.button(QDialogButtonBox.Close).setIcon(fluent_icon("close"))
        buttons.rejected.connect(self.reject)
        layout.addWidget(buttons)


def show_licenses(parent):
    LicenseDialog(parent).exec_()
