"""Modeless, document-bound annotation management without PDF rasterization."""

import os

from PyQt5.QtCore import Qt, QTimer
from PyQt5.QtWidgets import (
    QAction, QComboBox, QDialog, QDialogButtonBox, QHBoxLayout, QLabel,
    QLineEdit, QMenu, QPushButton, QSplitter, QTextEdit, QTreeWidget,
    QTreeWidgetItem, QVBoxLayout,
)

from .access import command_allowed
from .i18n import localize, tr
from .icons import fluent_icon


EDITABLE_COMMENT_KINDS = frozenset(("Text", "Highlight", "Underline", "StrikeOut", "Squiggly"))


def annotation_kind(kind):
    labels = {
        "Text": localize('Note', context='annotation_manager'), "Highlight": localize('Highlight', context='annotation_manager'),
        "Underline": localize('Underline', context='annotation_manager'), "StrikeOut": localize('Strikeout', context='annotation_manager'),
        "Squiggly": localize('Squiggly underline', context='annotation_manager'),
    }
    return labels.get(kind, kind)


class _AnnotationItem(QTreeWidgetItem):
    def __lt__(self, other):
        if self.treeWidget().sortColumn() == 0:
            page = self.data(0, Qt.UserRole)["page"]
            other_page = other.data(0, Qt.UserRole)["page"]
            return page is not None and (other_page is None or page < other_page)
        return super().__lt__(other)


class AnnotationManager(QDialog):
    def __init__(self, owner):
        super().__init__(owner, Qt.Window | Qt.WindowMinMaxButtonsHint | Qt.WindowCloseButtonHint)
        self.setObjectName("annotationManager")
        self.setModal(False)
        self.resize(860, 580)
        self.owner = owner
        self.document = None
        self._page = 0
        self._selection_key = None
        self._timer = QTimer(self)
        self._timer.setSingleShot(True)
        self._timer.timeout.connect(self._load_next_page)

        layout = QVBoxLayout(self)
        filters = QHBoxLayout()
        self.search = QLineEdit()
        self.search.setPlaceholderText(localize('Search content, highlighted text or author', context='annotation_manager'))
        self.search.setClearButtonEnabled(True)
        self.search.textChanged.connect(self.apply_filter)
        filters.addWidget(self.search, 1)
        self.kind_filter = QComboBox()
        for label, kind in ((localize('All types', context='annotation_manager'), "all"),
                            (localize('Notes', context='annotation_manager'), "Text"),
                            (localize('Highlights', context='annotation_manager'), "Highlight"),
                            (localize('Other annotations', context='annotation_manager'), "other")):
            self.kind_filter.addItem(label, kind)
        self.kind_filter.currentIndexChanged.connect(self.apply_filter)
        filters.addWidget(self.kind_filter)
        self.refresh_button = QPushButton(localize('Refresh', context='annotation_manager'))
        self.refresh_button.clicked.connect(self.refresh)
        filters.addWidget(self.refresh_button)
        layout.addLayout(filters)

        splitter = QSplitter(Qt.Vertical)
        self.table = QTreeWidget()
        self.table.setObjectName("annotationTable")
        self.table.setRootIsDecorated(False)
        self.table.setAlternatingRowColors(True)
        self.table.setUniformRowHeights(True)
        self.table.setHeaderLabels([localize('Page', context='annotation_manager'), localize('Type', context='annotation_manager'),
                                    localize('Content / highlighted text', context='annotation_manager'),
                                    localize('Author', context='annotation_manager')])
        self.table.setColumnWidth(0, 65)
        self.table.setColumnWidth(1, 110)
        self.table.setColumnWidth(2, 460)
        self.table.itemSelectionChanged.connect(self._selection_changed)
        self.table.itemActivated.connect(lambda *_args: self.go_to_selected())
        self.table.setContextMenuPolicy(Qt.CustomContextMenu)
        self.table.customContextMenuRequested.connect(self._context_menu)
        splitter.addWidget(self.table)
        self.details = QTextEdit()
        self.details.setObjectName("annotationDetails")
        self.details.setReadOnly(True)
        self.details.setPlaceholderText(localize('Select an annotation to see its full content.', context='annotation_manager'))
        splitter.addWidget(self.details)
        splitter.setSizes([340, 140])
        layout.addWidget(splitter, 1)
        self.count_label = QLabel()
        layout.addWidget(self.count_label)

        actions = QHBoxLayout()
        self.go_button = QPushButton(localize('Go to', context='annotation_manager'))
        self.go_button.setIcon(fluent_icon("extract"))
        self.go_button.clicked.connect(self.go_to_selected)
        self.edit_button = QPushButton(localize('Edit comment…', context='annotation_manager'))
        self.edit_button.setIcon(fluent_icon("edit"))
        self.edit_button.clicked.connect(self.edit_selected)
        self.delete_button = QPushButton(tr("주석 삭제"))
        self.delete_button.setIcon(fluent_icon("delete"))
        self.delete_button.clicked.connect(self.delete_selected)
        for button in (self.go_button, self.edit_button, self.delete_button):
            actions.addWidget(button)
        actions.addStretch()
        self.undo_button = QPushButton(tr("실행 취소"))
        self.redo_button = QPushButton(tr("다시 실행"))
        self.undo_button.clicked.connect(lambda: self._history(False))
        self.redo_button.clicked.connect(lambda: self._history(True))
        actions.addWidget(self.undo_button)
        actions.addWidget(self.redo_button)
        self.save_button = QPushButton(tr("저장"))
        self.save_button.setIcon(fluent_icon("save"))
        self.save_button.clicked.connect(self._save)
        actions.addWidget(self.save_button)
        layout.addLayout(actions)
        close = QDialogButtonBox(QDialogButtonBox.Close)
        close.rejected.connect(self.reject)
        layout.addWidget(close)
        for button in self.findChildren(QPushButton):
            button.setAutoDefault(False)

        delete_action = QAction(self.table)
        delete_action.setShortcut("Delete")
        delete_action.setShortcutContext(Qt.WidgetShortcut)
        delete_action.triggered.connect(self.delete_selected)
        self.table.addAction(delete_action)
        self._selection_changed()

    def selected(self):
        item = self.table.currentItem()
        return item.data(0, Qt.UserRole) if item is not None and not item.isHidden() else None

    def _valid_document(self):
        return self.document is not None and self.owner.doc is self.document

    def refresh(self):
        previous = self.selected()
        self._selection_key = self._row_key(previous) if previous else None
        self._timer.stop()
        self.document = self.owner.doc
        self._page = 0
        self.table.clear()
        self.table.setSortingEnabled(False)
        name = os.path.basename(self.document.path) if self.document else ""
        title = localize('Annotation manager', context='annotation_manager') + (" — " + name if name else "")
        self.setProperty("_spdf_i18n_source_windowTitle", title)
        self.setWindowTitle(title)
        self._selection_changed()
        self._update_count()
        if self.document is not None and self.isVisible():
            memos = getattr(self.owner, "source_memos", None)
            if memos is None:
                self._timer.start(0)
            else:
                self._load_source_memos(memos)

    def _load_source_memos(self, memos):
        self._page = self.document.page_count
        first = None
        for index, memo in enumerate(memos):
            page, quote = self.owner.source_memo_location(memo)
            item = self._add_annotation(dict(page=page, id=index, xref=None, source_memo=True,
                                             kind="Text", text=memo.text, author=memo.author, quote=quote,
                                             editable=getattr(memo, "editable", True)))
            if first is None and not item.isHidden():
                first = item
        self._finish_loading()
        if self.selected() is None and first is not None:
            self.table.setCurrentItem(first)

    @staticmethod
    def _row_key(data):
        if data.get("source_memo"):
            return "source", data["id"]
        return data["page"], data["xref"], data.get("id")

    def select_source_memo(self, index):
        self.search.clear()
        self.kind_filter.setCurrentIndex(0)
        for row in range(self.table.topLevelItemCount()):
            item = self.table.topLevelItem(row)
            data = item.data(0, Qt.UserRole)
            if data.get("source_memo") and data["id"] == index:
                self.table.setCurrentItem(item)
                self.table.scrollToItem(item)
                break

    def _add_annotation(self, data):
        preview = data["text"] or data.get("quote", "") or localize('(No content)', context='annotation_manager')
        page = str(data["page"] + 1) if data["page"] is not None else "—"
        item = _AnnotationItem([page, annotation_kind(data["kind"]),
                                " ".join(preview.split())[:160], data.get("author", "")])
        item.setData(0, Qt.UserRole, data)
        item.setToolTip(2, preview[:2000])
        self.table.addTopLevelItem(item)
        item.setHidden(not self._matches(data))
        if self._row_key(data) == self._selection_key and not item.isHidden():
            self.table.setCurrentItem(item)
        return item

    def _load_next_page(self):
        if not self.isVisible() or not self._valid_document():
            return
        try:
            annotations = self.document.annots(self._page, include_text=True)
        except Exception as error:
            self._set_count_text(localize('Unable to read annotations: ', context='annotation_manager') + str(error))
            self.table.setSortingEnabled(True)
            return
        for annotation in annotations:
            self._add_annotation(dict(annotation, page=self._page))
        self._page += 1
        if self._page < self.document.page_count:
            self._update_count()
            self._timer.start(1)
        else:
            self._finish_loading()

    def _finish_loading(self):
        self.table.setSortingEnabled(True)
        self.table.sortItems(0, Qt.AscendingOrder)
        self._update_count()
        self._selection_changed()

    def _matches(self, data):
        kind = self.kind_filter.currentData()
        if kind == "other" and data["kind"] in ("Text", "Highlight"):
            return False
        if kind not in ("all", "other") and kind != data["kind"]:
            return False
        query = self.search.text().strip().casefold()
        page = str(data["page"] + 1) if data["page"] is not None else ""
        return not query or query in " ".join((page, data["text"],
            data.get("quote", ""), data.get("author", ""), annotation_kind(data["kind"]))).casefold()

    def apply_filter(self, *_args):
        for index in range(self.table.topLevelItemCount()):
            item = self.table.topLevelItem(index)
            item.setHidden(not self._matches(item.data(0, Qt.UserRole)))
        self._selection_changed()
        self._update_count()

    def _update_count(self):
        total = self.table.topLevelItemCount()
        visible = sum(not self.table.topLevelItem(i).isHidden() for i in range(total))
        text = localize('%d / %d annotations', context='annotation_manager') % (visible, total)
        if self.document is not None and self._page < self.document.page_count:
            text += localize(' · Reading page %d / %d…', context='annotation_manager') % (self._page + 1, self.document.page_count)
        elif self.document is not None and getattr(self.owner, "locating_source_memos", lambda: False)():
            text += localize(' · Finding memo locations…', context='annotation_manager')
        self._set_count_text(text)

    def _set_count_text(self, text):
        # Automatic widget translation must not restore an earlier count.
        self.count_label.setProperty("_spdf_i18n_source_text", text)
        self.count_label.setText(text)

    def update_actions(self):
        data = self.selected()
        valid = self._valid_document()
        allowed = valid and command_allowed(self.owner, "annotation")
        source = valid and getattr(self.owner, "can_edit_source_memos", lambda: False)()
        self.go_button.setEnabled(valid and data is not None and data["page"] is not None)
        self.edit_button.setEnabled(data is not None and (
            (source and data.get("editable", False)) or
            (allowed and data["kind"] in EDITABLE_COMMENT_KINDS)))
        self.delete_button.setEnabled(allowed and data is not None)
        self.save_button.setEnabled(source or (valid and command_allowed(self.owner, "save")))
        if source:
            undo, redo = self.owner._text_undo.canUndo(), self.owner._text_undo.canRedo()
        elif valid and self.document.annotation_mode:
            undo, redo = self.document.can_undo_annotation, self.document.can_redo_annotation
        else:
            undo, redo = bool(getattr(self.owner, "_undo_stack", ())), bool(getattr(self.owner, "_redo_stack", ()))
        history = source or (valid and command_allowed(self.owner, "history"))
        self.undo_button.setEnabled(history and undo)
        self.redo_button.setEnabled(history and redo)

    def _selection_changed(self):
        self.update_actions()
        data = self.selected()
        text = data["text"] if data else ""
        if data and data.get("quote"):
            label = (localize('Text with the memo\n', context='annotation_manager') if data.get("source_memo")
                     else localize('Highlighted text:\n', context='annotation_manager'))
            text += ("\n\n" if text else "") + label + data["quote"]
        self.details.setPlainText(text)

    def go_to_selected(self):
        data = self.selected()
        if self._valid_document() and data and data["page"] is not None:
            if data.get("source_memo"):
                self.owner.navigate_to_source_memo(data["id"])
            else:
                self.owner.navigate_to_annotation(data["page"], data["xref"])

    def edit_selected(self):
        data = self.selected()
        if self._valid_document() and data and self.edit_button.isEnabled():
            if data.get("source_memo"):
                self.owner.edit_source_memo(data["id"])
            else:
                self.owner.edit_managed_annotation(data["page"], data["xref"])

    def delete_selected(self):
        data = self.selected()
        if self._valid_document() and data and self.delete_button.isEnabled():
            self.owner.delete_managed_annotation(data["page"], data["xref"])

    def _history(self, forward):
        if self._valid_document() and (self.redo_button if forward else self.undo_button).isEnabled():
            (self.owner.redo if forward else self.owner.undo)()

    def _save(self):
        if self._valid_document() and self.save_button.isEnabled():
            if self.owner.save():
                self.refresh()

    def _context_menu(self, position):
        item = self.table.itemAt(position)
        if item is None:
            return
        self.table.setCurrentItem(item)
        menu = QMenu(self)
        for button, callback in ((self.go_button, self.go_to_selected), (self.edit_button, self.edit_selected),
                                  (self.delete_button, self.delete_selected)):
            action = menu.addAction(button.icon(), button.text(), callback)
            action.setEnabled(button.isEnabled())
        menu.exec_(self.table.viewport().mapToGlobal(position))

    def showEvent(self, event):
        super().showEvent(event)
        self.refresh()

    def hideEvent(self, event):
        self._timer.stop()
        super().hideEvent(event)

    def reset(self):
        self._timer.stop()
        self.hide()
        self.document = None
        self.table.clear()
        self._selection_changed()
