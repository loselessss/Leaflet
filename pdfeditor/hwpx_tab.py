"""Leaflet's HWPX reader and limited original-file editor."""

from pathlib import Path
import tempfile

from PyQt5.QtCore import QAbstractTableModel, QFileSystemWatcher, QModelIndex, QProcess, QProcessEnvironment
from PyQt5.QtCore import QEvent, Qt, QTimer
from PyQt5.QtGui import QPixmap
from PyQt5.QtWidgets import QDockWidget, QHeaderView, QLabel, QMessageBox, QProgressBar
from PyQt5.QtWidgets import QTableView, QUndoCommand, QUndoStack, QVBoxLayout, QWidget

from .app import DocumentTab
from .core import Document
from .document_snapshot import DocumentSnapshot
from .hwpx import HWPX_ERRORS, HwpxDocument, embedded_preview, renderer_path
from .i18n import localize


class _TextChange(QUndoCommand):
    def __init__(self, model, row, old, new):
        super().__init__()
        self.model, self.row, self.old, self.new = model, row, old, new

    def undo(self):
        self.model.update(self.row, self.old)

    def redo(self):
        self.model.update(self.row, self.new)


class _TextModel(QAbstractTableModel):
    def __init__(self, fields, undo, parent):
        super().__init__(parent)
        self.fields, self.undo = fields, undo
        self.values = {}

    def rowCount(self, parent=QModelIndex()):
        return 0 if parent.isValid() else len(self.fields)

    def columnCount(self, parent=QModelIndex()):
        return 0 if parent.isValid() else 2

    def headerData(self, section, orientation, role=Qt.DisplayRole):
        if orientation == Qt.Horizontal and role == Qt.DisplayRole:
            return (localize("Location", "위치"), localize("Text", "텍스트"))[section]
        return super().headerData(section, orientation, role)

    def data(self, index, role=Qt.DisplayRole):
        if not index.isValid() or role not in (Qt.DisplayRole, Qt.EditRole):
            return None
        field = self.fields[index.row()]
        if index.column() == 1:
            return self.values.get(index.row(), field.text)
        kind = localize("Table cell", "표 셀") if field.cell else localize("Body", "본문")
        return f"{Path(field.section).stem} · {field.paragraph} · {kind}"

    def flags(self, index):
        flags = super().flags(index)
        return flags | Qt.ItemIsEditable if index.isValid() and index.column() == 1 else flags

    def setData(self, index, value, role=Qt.EditRole):
        if role != Qt.EditRole or not index.isValid() or index.column() != 1:
            return False
        previous = self.data(index, Qt.EditRole)
        if value != previous:
            self.undo.push(_TextChange(self, index.row(), previous, value))
        return True

    def update(self, row, value):
        self.values[row] = value
        index = self.index(row, 1)
        self.dataChanged.emit(index, index, [Qt.DisplayRole, Qt.EditRole])


class HwpxTab(DocumentTab):
    """Use the PDF document UI with a private projection of an HWPX file."""

    @property
    def read_only(self):
        return True  # All PDF editing operations target the private projection.

    @property
    def annotations_enabled(self):
        return False

    def __init__(self, shell):
        super().__init__(shell)
        self._source = None
        self._folder = None
        self._loading_preview = False
        self._preview_number = 0
        self._watcher = QFileSystemWatcher(self)
        self._watcher.fileChanged.connect(self._source_changed)
        self._process = QProcess(self)
        self._process.setStandardOutputFile(QProcess.nullDevice())
        self._process.setStandardErrorFile(QProcess.nullDevice())
        env = QProcessEnvironment.systemEnvironment()
        env.insert("RHWP_WEBFONT_OFFLINE", "1")
        self._process.setProcessEnvironment(env)
        self._process.finished.connect(self._preview_finished)
        self._process.errorOccurred.connect(self._preview_error)
        self._preview_timer = QTimer(self, singleShot=True, interval=60000)
        self._preview_timer.timeout.connect(self._process.kill)

        self._loading_panel = QWidget(self.view)
        self._loading_panel.setAttribute(Qt.WA_TransparentForMouseEvents)
        panel = QVBoxLayout(self._loading_panel)
        panel.addStretch()
        self._loading_image = QLabel(self._loading_panel)
        self._loading_image.hide()
        panel.addWidget(self._loading_image, alignment=Qt.AlignHCenter)
        message = QLabel(localize("Opening document…", "문서를 불러오는 중…"), self._loading_panel)
        panel.addWidget(message, alignment=Qt.AlignHCenter)
        progress = QProgressBar(self._loading_panel)
        progress.setRange(0, 0)
        progress.setTextVisible(False)
        progress.setFixedWidth(160)
        panel.addWidget(progress, alignment=Qt.AlignHCenter)
        panel.addStretch()
        self._loading_panel.hide()
        self.view.installEventFilter(self)

        self._text_undo = QUndoStack(self)
        self._text_undo.indexChanged.connect(self._text_changed)
        self._text_undo.cleanChanged.connect(lambda _clean: self._update_edit_actions())
        self._text_dock = QDockWidget(localize("Edit text", "텍스트 편집"), self)
        self._table = QTableView(self._text_dock)
        self._table.setSelectionBehavior(QTableView.SelectRows)
        self._text_dock.setWidget(self._table)
        self.addDockWidget(Qt.RightDockWidgetArea, self._text_dock)
        self._text_dock.hide()
        self._text_dock.visibilityChanged.connect(
            lambda _visible: self._edit_act.setChecked(not self._text_dock.isHidden()))
        self._edit_act.setVisible(shell.workspace_mode != "reader" and not shell.read_only)

    def open_path(self, path):
        self._open_error = None
        try:
            self._source = HwpxDocument(path)
            self._folder = tempfile.TemporaryDirectory(
                prefix="leaflet-hwpx-", ignore_cleanup_errors=True)
        except HWPX_ERRORS as error:
            self._show_open_error(str(error))
            return
        self._table.setModel(_TextModel(self._source.fields, self._text_undo, self._table))
        self._table.horizontalHeader().setSectionResizeMode(0, QHeaderView.ResizeToContents)
        self._table.horizontalHeader().setSectionResizeMode(1, QHeaderView.Stretch)
        self._loading_preview = True
        if not self._start_preview():
            self._loading_preview = False
            self._show_open_error(localize(
                "The HWPX preview engine is missing.", "HWPX 미리보기 엔진을 찾을 수 없습니다."))
            return
        image = embedded_preview(self._source.path)
        thumbnail = QPixmap()
        if image and thumbnail.loadFromData(image, "PNG"):
            self._loading_image.setPixmap(thumbnail.scaled(
                240, 260, Qt.KeepAspectRatio, Qt.SmoothTransformation))
            self._loading_image.show()
        self._loading_panel.setGeometry(self.view.viewport().geometry())
        self._loading_panel.raise_()
        self._loading_panel.show()

    def eventFilter(self, watched, event):
        if watched is self.view and event.type() == QEvent.Resize:
            self._loading_panel.setGeometry(self.view.viewport().geometry())
        return super().eventFilter(watched, event)

    def _show_open_error(self, message):
        self._open_error = message
        if not getattr(self, "_listed_file_open", False):
            QMessageBox.warning(self, localize("Could not open HWPX", "HWPX 열기 실패"), message)

    def _start_preview(self):
        if getattr(self, "_closing_doc", False) or self._process.state() != QProcess.NotRunning:
            return False
        renderer = renderer_path()
        if not renderer:
            return False
        self._preview_number += 1
        self._preview_file = Path(self._folder.name) / f"preview-{self._preview_number}.pdf"
        self._preview_revision = self._source.revision
        self.statusBar().showMessage(localize("Preparing page preview…", "페이지 미리보기 준비 중…"))
        self._process.start(renderer, [
            "export-pdf", self._source.path, "-o", str(self._preview_file),
            "--fallback-mono", "Malgun Gothic",
        ])
        self._preview_timer.start()
        return True

    def _preview_error(self, error):
        if error == QProcess.FailedToStart:
            self._preview_finished(1, QProcess.CrashExit)

    def _preview_finished(self, code, _status):
        self._preview_timer.stop()
        if getattr(self, "_closing_doc", False):
            return
        path = self._preview_file
        try:
            if self._source.revision != self._preview_revision:
                QTimer.singleShot(0, self._start_preview)
                return
            if code or not path.is_file():
                raise ValueError(localize("Could not render the HWPX preview.",
                                          "HWPX 미리보기를 만들지 못했습니다."))
            preview = Document(self._source.path, read_only=True, annotations_enabled=False,
                               snapshot=DocumentSnapshot(path, root=self._folder.name))
        except HWPX_ERRORS as error:
            if self._loading_preview:
                self._loading_preview = False
                self._loading_panel.hide()
                self._show_open_error(str(error))
                self._shell._finish_tab_load(self)
            else:
                self.statusBar().showMessage(str(error), 8000)
            return
        finally:
            try:
                path.unlink(missing_ok=True)
            except OSError:
                pass

        previous = self.doc
        if previous is not None:
            self._pending_view_state = self.capture_view_state()
            self.view.clear()
            self._cache.clear()
        self._set_document(preview, self._source.path)
        QTimer.singleShot(0, lambda d=preview, rev=self._preview_revision:
                          self._cache_first_page(d, rev))
        if previous is not None:
            previous.close()
        self.statusBar().clearMessage()
        if self._loading_preview:
            self._loading_preview = False
            self._loading_panel.hide()
            if self._shell.read_only:
                self._watcher.addPath(self._source.path)
            elif self._shell.workspace_mode == "editor" and self._can_edit_text():
                self._text_dock.show()
            self._shell._finish_tab_load(self)

    def _cache_first_page(self, document, revision):
        if self.doc is document and not getattr(self, "_closing_doc", False):
            from .home_preview_worker import cache_converted_preview
            try:
                cache_converted_preview(document._doc, document.path, revision)
            except HWPX_ERRORS:
                pass

    def _source_changed(self, path):
        if getattr(self, "_closing_doc", False):
            return
        try:
            source = HwpxDocument(path)
        except HWPX_ERRORS:
            return
        if path not in self._watcher.files():
            self._watcher.addPath(path)
        if source.revision != self._source.revision:
            self._source = source
            self._start_preview()

    def _can_edit_text(self):
        return bool(self._source and not self._source.signed and not self._shell.read_only)

    def _workspace_mode_label(self):
        return localize("Edit", "편집") if self._can_edit_text() else localize("Read", "읽기")

    def toggle_edit_mode(self):
        if self._can_edit_text() and self.doc is not None:
            self._text_dock.setVisible(self._text_dock.isHidden())
        self._edit_act.setChecked(not self._text_dock.isHidden())

    def _update_edit_actions(self):
        super()._update_edit_actions()
        if not hasattr(self, "_text_undo"):
            return
        allowed = self._can_edit_text()
        if self._open_editor_act is not None:
            self._open_editor_act.setEnabled(bool(self._source and not self._source.signed))
        for action in (self._edit_act, self._save_act, self._undo_act, self._redo_act):
            action.setVisible(allowed)
        self._edit_act.setEnabled(allowed)
        self._save_act.setEnabled(allowed)
        self._undo_act.setEnabled(allowed and self._text_undo.canUndo())
        self._redo_act.setEnabled(allowed and self._text_undo.canRedo())

    def _text_changed(self, _index):
        self._dirty = not self._text_undo.isClean()
        self._recovery.revision += 1
        self._update_edit_actions()
        self._update_title()

    def undo(self):
        if self._can_edit_text():
            self._text_undo.undo()

    def redo(self):
        if self._can_edit_text():
            self._text_undo.redo()

    def save(self):
        if not self._can_edit_text():
            return False
        if not self._text_dock.isHidden():
            self._table.setFocus()
        if not self._dirty:
            return True
        try:
            self._source = self._source.save(self._table.model().values)
        except HWPX_ERRORS as error:
            QMessageBox.warning(self, localize("Could not save HWPX", "HWPX 저장 실패"), str(error))
            return False
        self._text_undo.setClean()
        self._text_changed(self._text_undo.index())
        self._start_preview()
        return True

    def maybe_save(self):
        if not self._text_dock.isHidden():
            self._table.setFocus()
        if not self._dirty:
            return True
        result = QMessageBox.question(self, localize("Save HWPX", "HWPX 저장"),
            localize("Save changes to this HWPX file?", "이 HWPX 파일의 변경사항을 저장할까요?"),
            QMessageBox.Save | QMessageBox.Discard | QMessageBox.Cancel, QMessageBox.Save)
        return result == QMessageBox.Discard or (result == QMessageBox.Save and self.save())

    def prepare_close_doc(self):
        super().prepare_close_doc()
        if self._process.state() != QProcess.NotRunning:
            self._process.kill()

    def close_doc(self):
        self.prepare_close_doc()
        if self._process.state() != QProcess.NotRunning:
            self._process.waitForFinished(1000)
        super().close_doc()
        if self._folder:
            self._folder.cleanup()
            self._folder = None
