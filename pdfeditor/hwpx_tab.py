"""Leaflet's HWPX reader and limited original-file editor."""

from dataclasses import replace
from pathlib import Path
import tempfile

from PyQt5.QtCore import QAbstractTableModel, QFileSystemWatcher, QModelIndex, QProcess, QProcessEnvironment
from PyQt5.QtCore import QRectF, Qt, QTimer
from PyQt5.QtWidgets import QDockWidget, QHeaderView, QInputDialog, QMenu, QMessageBox, QTableView, QUndoCommand, QUndoStack

from .legacy_app import DocumentTab
from .core import Document
from .document_snapshot import DocumentSnapshot
from .filetypes import is_hwp
from .hwpx import HWPX_ERRORS, HwpDocument, HwpxDocument, NewHwpxMemo, normalize_memo, renderer_path
from .hwpx_memo_location import MemoLocation, MemoLocator, layout_memo_locations, layout_sections
from .i18n import localize, tr
from .meta import APP_NAME
from .textsel import _ordered_words, words_to_text


class _TextChange(QUndoCommand):
    def __init__(self, model, row, old, new):
        super().__init__()
        self.model, self.row, self.old, self.new = model, row, old, new

    def undo(self):
        self.model.update(self.row, self.old)

    def redo(self):
        self.model.update(self.row, self.new)


class _MemoChange(QUndoCommand):
    def __init__(self, values, index, old, new):
        super().__init__()
        self.values = values
        self.index = index
        self.old = old
        self.new = new

    def undo(self):
        if self.old is None:
            del self.values[self.index]
        else:
            self.values[self.index] = self.old

    def redo(self):
        if self.old is None:
            self.values.insert(self.index, self.new)
        else:
            self.values[self.index] = self.new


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
            return (localize('Location', context='hwpx_tab'), localize('Text', context='hwpx_tab'))[section]
        return super().headerData(section, orientation, role)

    def data(self, index, role=Qt.DisplayRole):
        if not index.isValid() or role not in (Qt.DisplayRole, Qt.EditRole):
            return None
        field = self.fields[index.row()]
        if index.column() == 1:
            return self.values.get(index.row(), field.text)
        kind = localize('Table cell', context='hwpx_tab') if field.cell else localize('Body', context='hwpx_tab')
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
        self._is_hwp = False
        self._source = None
        self._edit_base = None
        self._memo_values = []
        self._saved_text_values = {}
        self._saved_new_memo_ids = frozenset()
        self._displayed_text_values = {}
        self._preview_text_values = {}
        self.source_memos = ()
        self._memo_locations = {}
        self._memo_location_hints = {}
        self._memo_locator = None
        self._memo_location_timer = QTimer(self, singleShot=True)
        self._memo_location_timer.timeout.connect(self._index_next_memo_page)
        self._memo_layout_request = None
        self._open_memo_manager_pending = False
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
        self._memo_layout_process = QProcess(self)
        self._memo_layout_process.setStandardErrorFile(QProcess.nullDevice())
        self._memo_layout_process.setProcessEnvironment(env)
        self._memo_layout_process.finished.connect(self._memo_layout_finished)
        self._memo_layout_process.errorOccurred.connect(self._memo_layout_error)
        self._memo_layout_timer = QTimer(self, singleShot=True, interval=30000)
        self._memo_layout_timer.timeout.connect(self._memo_layout_process.kill)

        self._text_undo = QUndoStack(self)
        self._text_undo.indexChanged.connect(self._text_changed)
        self._text_undo.cleanChanged.connect(lambda _clean: self._update_edit_actions())
        self._text_dock = QDockWidget(localize('Edit text', context='hwpx_tab'), self)
        self._table = QTableView(self._text_dock)
        self._table.setSelectionBehavior(QTableView.SelectRows)
        self._text_dock.setWidget(self._table)
        self.addDockWidget(Qt.RightDockWidgetArea, self._text_dock)
        self._text_dock.hide()
        self._text_dock.visibilityChanged.connect(
            lambda _visible: self._edit_act.setChecked(not self._text_dock.isHidden()))
        self._edit_act.setVisible(shell.workspace_mode != "reader" and not shell.read_only)
        self._add_note_act.setText(localize('Add memo to selection…', context='hwpx_tab'))
        self._add_note_act.setVisible(False)

    def open_path(self, path):
        self._open_error = None
        self._is_hwp = is_hwp(path)
        try:
            self._source = HwpDocument(path) if self._is_hwp else HwpxDocument(path)
            self._edit_base = self._source
            self._memo_values = list(self._source.memos)
            self._folder = tempfile.TemporaryDirectory(
                prefix="leaflet-hwp-" if self._is_hwp else "leaflet-hwpx-",
                ignore_cleanup_errors=True)
        except HWPX_ERRORS as error:
            self._show_open_error(str(error))
            return
        self._table.setModel(_TextModel(self._source.fields, self._text_undo, self._table))
        self._table.horizontalHeader().setSectionResizeMode(0, QHeaderView.ResizeToContents)
        self._table.horizontalHeader().setSectionResizeMode(1, QHeaderView.Stretch)
        self._loading_preview = True
        if not self._start_preview():
            self._loading_preview = False
            msg = ("HWP 미리보기 엔진을 찾을 수 없습니다." if self._is_hwp
                   else localize('The HWPX preview engine is missing.', context='hwpx_tab'))
            self._show_open_error(msg)

    def _show_open_error(self, message):
        self._open_error = message
        if not getattr(self, "_listed_file_open", False):
            title = ("HWP 열기 실패" if self._is_hwp
                     else localize('Could not open HWPX', context='hwpx_tab'))
            QMessageBox.warning(self, title, message)

    def _start_preview(self):
        if getattr(self, "_closing_doc", False) or self._process.state() != QProcess.NotRunning:
            return False
        renderer = renderer_path()
        if not renderer:
            return False
        self._preview_number += 1
        if self._memo_layout_process.state() != QProcess.NotRunning:
            self._memo_layout_process.kill()
        self._preview_file = Path(self._folder.name) / f"preview-{self._preview_number}.pdf"
        self._preview_revision = self._source.revision
        self._preview_text_values = self._saved_text_values
        self.statusBar().set_document_preparing(True, refreshing=self.doc is not None)
        self._preview_timer.start()
        self._process.start(renderer, [
            "export-pdf", self._source.path, "-o", str(self._preview_file),
            "--fallback-mono", "Malgun Gothic",
        ])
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
            stale_preview = self._source.revision != self._preview_revision
            if stale_preview and self._start_preview():
                return
            if code or stale_preview or not path.is_file():
                msg = ("HWP 미리보기를 만들지 못했습니다." if self._is_hwp
                       else localize('Could not render the HWPX preview.', context='hwpx_tab'))
                raise ValueError(msg)
            preview = Document(self._source.path, read_only=True, annotations_enabled=False,
                               snapshot=DocumentSnapshot(path, root=self._folder.name),
                               disk_render_cache=self._shell.disk_render_cache)
        except HWPX_ERRORS as error:
            self.statusBar().set_document_preparing(False)
            if self._loading_preview:
                self._loading_preview = False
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
            self._reset_textsel()
        self._displayed_text_values = self._preview_text_values
        self.source_memos = tuple(self._memo_values)
        self._prepare_memo_locations()
        self._set_document(preview, self._source.path)
        if self._memo_locator is not None:
            self._memo_location_timer.start(1)
        else:
            self._start_memo_layout()
        QTimer.singleShot(0, lambda d=preview, rev=self._preview_revision:
                          self._cache_first_page(d, rev))
        if previous is not None:
            previous.close()
        self.statusBar().clearMessage()
        self.statusBar().set_document_preparing(False)
        if self._loading_preview:
            self._loading_preview = False
            if self._shell.read_only:
                self._watcher.addPath(self._source.path)
            elif self._shell.workspace_mode == "editor" and self._can_edit_text():
                self._text_dock.show()
            self._open_memo_manager_pending = bool(self.source_memos)
            self._shell._finish_tab_load(self)
            self._show_pending_memo_manager()

    def showEvent(self, event):
        super().showEvent(event)
        if self._open_memo_manager_pending:
            QTimer.singleShot(0, self._show_pending_memo_manager)

    def _show_pending_memo_manager(self):
        if (self._open_memo_manager_pending and self.source_memos and self.isVisible()
                and not getattr(self, "_closing_doc", False)
                and self._shell._tabs.currentWidget() is self):
            self._open_memo_manager_pending = False
            self.toggle_notes_panel()

    def _memo_key(self, memo):
        if isinstance(memo, NewHwpxMemo):
            return self._edit_base.fields[memo.row].section, str(memo.field_id)
        return memo.section, memo.field_id

    def _prepare_memo_locations(self):
        self._memo_location_timer.stop()
        self._memo_locations.clear()
        self._memo_location_page = 0
        hints = {self._memo_key(memo): memo.location_hint for memo in self._source.memos
                 if memo.location_hint}
        for memo in self.source_memos:
            if not isinstance(memo, NewHwpxMemo) or self._memo_key(memo) in hints:
                continue
            field = self._edit_base.fields[memo.row]
            text = self._displayed_text_values.get(memo.row, field.text)
            try:
                start, end = memo.offsets(text)
            except ValueError:
                continue
            hints[self._memo_key(memo)] = text[start:end], text[max(0, start - 160):start], text[end:end + 160]
        self._memo_location_hints = hints
        locator = MemoLocator(hints)
        self._memo_locator = locator if locator else None

    def _index_next_memo_page(self):
        if self.doc is None or self._memo_locator is None or getattr(self, "_closing_doc", False):
            return
        page = self._memo_location_page
        try:
            self._memo_locator.add_page(page, self.doc._doc[page])
        except (RuntimeError, ValueError):
            self._memo_locator = None
            self._start_memo_layout()
            self._notes_changed()
            return
        self._memo_location_page += 1
        if self._memo_location_page < self.doc.page_count:
            self._memo_location_timer.start(1)
        else:
            self._memo_locations.update(self._memo_locator.locations())
            self._memo_locator = None
            self._start_memo_layout()
            self._notes_changed()

    def _start_memo_layout(self):
        if self._memo_layout_process.state() != QProcess.NotRunning:
            return
        section_names = self._source.section_names
        sections = {name: i for i, name in enumerate(section_names)}
        addresses = {self._memo_key(memo): (sections[memo.section], *memo.layout_address)
                     for memo in self._source.memos if memo.layout_address}
        if not addresses.keys() - self._memo_locations.keys():
            return
        page_sections = (0,) * self.doc.page_count if len(section_names) == 1 else ()
        self._run_memo_layout(addresses, page_sections)

    def _run_memo_layout(self, addresses, page_sections):
        command = "dump-extents" if page_sections else "dump-pages"
        output = Path(self._folder.name) / f"memo-{self._preview_number}-{command}.txt"
        self._memo_layout_request = (self.doc, self._preview_number, addresses, page_sections, output)
        self._memo_layout_process.setStandardOutputFile(str(output))
        args = [command, self._source.path]
        if not page_sections:
            args.append("--json")
        self._memo_layout_timer.start()
        self._memo_layout_process.start(renderer_path() or "", args)

    def _memo_layout_error(self, error):
        if error == QProcess.FailedToStart:
            self._memo_layout_finished(1, QProcess.CrashExit)

    def _memo_layout_finished(self, code, _status):
        self._memo_layout_timer.stop()
        request, self._memo_layout_request = self._memo_layout_request, None
        if request is None:
            return
        document, preview, addresses, page_sections, output = request
        current = (not getattr(self, "_closing_doc", False) and self.doc is document
                   and preview == self._preview_number)
        next_sections = ()
        try:
            if current and not code:
                self._source._check_revision()
                if page_sections:
                    sizes = [document.page_size(page) for page in range(document.page_count)]
                    self._memo_locations.update(layout_memo_locations(
                        output, page_sections, sizes, addresses, self._memo_locations))
                else:
                    next_sections = layout_sections(
                        output, document.page_count, len(self._source.section_names))
        except (OSError, ValueError, RuntimeError, KeyError, TypeError):
            pass
        finally:
            try:
                output.unlink(missing_ok=True)
            except OSError:
                pass
        if next_sections:
            self._run_memo_layout(addresses, next_sections)
        elif current:
            self._notes_changed()

    def locating_source_memos(self):
        return self._memo_locator is not None or self._memo_layout_request is not None

    def source_memo_location(self, memo):
        key = self._memo_key(memo)
        location = self._memo_locations.get(key)
        page = location.page if location is not None else (0 if self.doc.page_count == 1 else None)
        hint = self._memo_location_hints.get(key, ())
        return page, hint[0] if hint else ""

    def navigate_to_source_memo(self, index):
        if self.doc is None or not 0 <= index < len(self.source_memos):
            return False
        memo = self.source_memos[index]
        page, _quote = self.source_memo_location(memo)
        if page is None:
            return False
        self._shell._tabs.setCurrentWidget(self)
        self.show_page(page)
        location = self._memo_locations.get(self._memo_key(memo))
        if location is not None and location.rects:
            rects = [QRectF(x0, y0, x1 - x0, y1 - y0) for x0, y0, x1, y1 in location.rects]
            self.view.canvas.set_selection(rects)
            self.view.ensure_rect_visible(rects[0])
        self._shell.raise_()
        return self.page_index == page

    def can_edit_source_memos(self):
        reader = self._shell.workspace_mode == "reader" and self._shell.annotations_enabled
        return bool(self.doc is not None and self._source is not None
                    and getattr(self._source, "editable", not self._source.signed)
                    and (reader or self._can_edit_text()) and not getattr(self, "_closing_doc", False))

    def edit_source_memo(self, index):
        if not self.can_edit_source_memos() or not 0 <= index < len(self._memo_values):
            return
        memo = self._memo_values[index]
        if not getattr(memo, "editable", True):
            return
        text = self._prompt_memo(memo.text)
        if text is not None and text != memo.text and self.can_edit_source_memos():
            if index < len(self._memo_values) and self._memo_values[index] is memo:
                self._text_undo.push(_MemoChange(self._memo_values, index, memo, replace(memo, text=text)))

    def _prompt_memo(self, previous=None):
        title = (localize('Add memo', context='hwpx_tab') if previous is None else
                 localize('Edit memo', context='hwpx_tab'))
        text, accepted = QInputDialog.getMultiLineText(
            self._annotation_manager or self, title, localize('Content', context='hwpx_tab'), previous or "")
        if accepted:
            try:
                return normalize_memo(text)
            except ValueError as error:
                self.statusBar().showMessage(str(error), 6000)
        return None

    def start_note_mode(self):
        if not self.can_edit_source_memos():
            return
        if not self._selected:
            self.set_interaction_mode("select", announce=False)
            self.statusBar().showMessage(localize('Select the text for the memo, then press Ctrl+M.', context='hwpx_tab'), 6000)
            return
        displayed, page = self.doc, self.page_index
        selection = _ordered_words(self._selected)
        words = _ordered_words(self._page_words(page))
        before = [word for word in words if word[5:8] < selection[0][5:8]][-12:]
        after = [word for word in words if word[5:8] > selection[-1][5:8]][:12]
        try:
            anchor = self._edit_base.memo_anchor(words_to_text(selection), self._displayed_text_values,
                                                (words_to_text(before), words_to_text(after)))
        except ValueError as error:
            self.statusBar().showMessage(str(error), 6000)
            return
        text = self._prompt_memo()
        if not text or not text.strip() or self.doc is not displayed or not self.can_edit_source_memos():
            return
        pending = self._memo_values[len(self._edit_base.memos):]
        try:
            values = self._table.model().values if self._can_edit_text() else {}
            memo = self._edit_base.new_memo(anchor, text, APP_NAME, pending, values)
        except ValueError as error:
            self.statusBar().showMessage(str(error), 6000)
            return
        index = len(self._memo_values)
        key = self._memo_key(memo)
        self._memo_location_hints[key] = (memo.anchor[memo.start:memo.end], "", "")
        self._memo_locations[key] = MemoLocation(page, tuple(word[:4] for word in selection))
        self._text_undo.push(_MemoChange(self._memo_values, index, None, memo))
        self.toggle_notes_panel()
        self._annotation_manager.select_source_memo(index)

    def on_context_menu(self, pt, global_pos):
        if self._selected and self.can_edit_source_memos():
            menu = QMenu(self)
            menu.addAction(tr("복사"), self.copy_selection)
            menu.addAction(self._add_note_act)
            menu.exec_(global_pos)
        else:
            super().on_context_menu(pt, global_pos)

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
            source = HwpDocument(path) if is_hwp(path) else HwpxDocument(path)
        except HWPX_ERRORS:
            return
        if path not in self._watcher.files():
            self._watcher.addPath(path)
        if source.revision != self._source.revision:
            if self._dirty:
                self.statusBar().showMessage(localize('This HWPX changed on disk. Reopen it before editing again.', context='hwpx_tab'), 8000)
                return
            self._source = self._edit_base = source
            self._memo_values = list(source.memos)
            self._saved_text_values = {}
            self._saved_new_memo_ids = frozenset()
            self._table.setModel(_TextModel(source.fields, self._text_undo, self._table))
            self._text_undo.clear()
            self._start_preview()

    def _can_edit_text(self):
        return bool(self._source
                    and getattr(self._source, "editable", not self._source.signed)
                    and not self._shell.read_only)

    def _workspace_mode_label(self):
        return localize('Edit', context='hwpx_tab') if self._can_edit_text() else localize('Read', context='hwpx_tab')

    def toggle_edit_mode(self):
        if self._can_edit_text() and self.doc is not None:
            self._text_dock.setVisible(self._text_dock.isHidden())
        self._edit_act.setChecked(not self._text_dock.isHidden())

    def _update_edit_actions(self):
        super()._update_edit_actions()
        if not hasattr(self, "_text_undo"):
            return
        text_allowed = self._can_edit_text()
        allowed = text_allowed or self.can_edit_source_memos()
        if self._open_editor_act is not None:
            self._open_editor_act.setEnabled(bool(
                self._source and getattr(self._source, "editable", not self._source.signed)))
        for action in (self._save_act, self._undo_act, self._redo_act):
            action.setVisible(allowed)
        self._edit_act.setVisible(text_allowed)
        self._edit_act.setEnabled(text_allowed)
        self._save_act.setEnabled(allowed)
        self._undo_act.setEnabled(allowed and self._text_undo.canUndo())
        self._redo_act.setEnabled(allowed and self._text_undo.canRedo())
        if hasattr(self, "_memo_values"):
            self._add_note_act.setVisible(self.can_edit_source_memos())

    def _text_changed(self, _index):
        self._dirty = not self._text_undo.isClean()
        self._recovery.revision += 1
        self._update_edit_actions()
        self._update_title()
        if self.can_edit_source_memos():
            memos = tuple(self._memo_values)
            if memos != self.source_memos:
                self.source_memos = memos
                self._notes_changed()
            elif self._annotation_manager is not None and self._annotation_manager.isVisible():
                self._annotation_manager.update_actions()

    def undo(self):
        if self._can_edit_text() or self.can_edit_source_memos():
            self._text_undo.undo()

    def redo(self):
        if self._can_edit_text() or self.can_edit_source_memos():
            self._text_undo.redo()

    def save(self):
        if not (self._can_edit_text() or self.can_edit_source_memos()):
            return False
        if not self._text_dock.isHidden():
            self._table.setFocus()
        if not self._dirty:
            return True
        try:
            if self._edit_base is self._source:
                # Memo markers split text runs. Replay commands against stable offsets after saving.
                self._edit_base = self._source.snapshot(Path(self._folder.name) / "original.hwpx")
            values = dict(self._table.model().values) if self._can_edit_text() else {}
            count = len(self._edit_base.memos)
            memo_texts = {index: memo.text for index, memo in enumerate(self._memo_values[:count])}
            new_memos = self._memo_values[count:]
            memo_ids = frozenset(memo.field_id for memo in new_memos)
            layout_changed = values != self._saved_text_values or memo_ids != self._saved_new_memo_ids
            self._source = self._edit_base.save(values, memo_texts=memo_texts,
                                              new_memos=new_memos, destination=self._source)
            self._saved_text_values = values
            self._saved_new_memo_ids = memo_ids
        except HWPX_ERRORS as error:
            QMessageBox.warning(self, localize('Could not save HWPX', context='hwpx_tab'), str(error))
            return False
        self._text_undo.setClean()
        self._text_changed(self._text_undo.index())
        if layout_changed:
            self._start_preview()
        elif self._process.state() == QProcess.NotRunning:
            self._preview_revision = self._source.revision
        return True

    def maybe_save(self):
        if not self._text_dock.isHidden():
            self._table.setFocus()
        if not self._dirty:
            return True
        result = QMessageBox.question(self, localize('Save HWPX', context='hwpx_tab'),
            localize('Save changes to this HWPX file?', context='hwpx_tab'),
            QMessageBox.Save | QMessageBox.Discard | QMessageBox.Cancel, QMessageBox.Save)
        return result == QMessageBox.Discard or (result == QMessageBox.Save and self.save())

    def prepare_close_doc(self):
        super().prepare_close_doc()
        self._memo_location_timer.stop()
        self._memo_locator = None
        self._memo_layout_timer.stop()
        self.statusBar().set_document_preparing(False)
        if self._process.state() != QProcess.NotRunning:
            self._process.kill()
        if self._memo_layout_process.state() != QProcess.NotRunning:
            self._memo_layout_process.kill()

    def close_doc(self):
        self.prepare_close_doc()
        if self._process.state() != QProcess.NotRunning:
            self._process.waitForFinished(1000)
        if self._memo_layout_process.state() != QProcess.NotRunning:
            self._memo_layout_process.waitForFinished(1000)
        super().close_doc()
        if self._folder:
            self._folder.cleanup()
            self._folder = None
