"""Per-save cleanup, image-PDF rasterization, and Illustrator round-trip policy."""

from PyQt5.QtWidgets import (
    QCheckBox, QComboBox, QDialog, QDialogButtonBox, QHBoxLayout,
    QLabel, QVBoxLayout,
)

from .i18n import localize


def choose_save_options(parent, *, compatibility_only=False, reader_mode=False,
                        show_illustrator=True, allow_rasterize=True):
    dialog = QDialog(parent)
    dialog.setWindowTitle(localize('PDF save options', context='save_options'))
    layout = QVBoxLayout(dialog)

    if compatibility_only:
        illustrator = QCheckBox(
            localize('Illustrator-compatible save (use current PDF content)', context='save_options')
        )
        illustrator.setObjectName("illustratorCompatibleSave")
        illustrator.setChecked(True)
        layout.addWidget(illustrator)
        hint = QLabel(localize(
            'Illustrator-compatible saving removes its private editing data so reopening uses the current PDF content. Original AI layer/effect editing information is not preserved; this does not create an AI file or guarantee full Illustrator editability. Unchecking it preserves existing Illustrator data, which may reopen old pages or content.',
            context='save_options',
        ))
        hint.setWordWrap(True)
        layout.addWidget(hint)
        buttons = QDialogButtonBox(QDialogButtonBox.Save | QDialogButtonBox.Cancel)
        buttons.button(QDialogButtonBox.Save).setText(localize('Save', context='save_options'))
        buttons.button(QDialogButtonBox.Cancel).setText(localize('Cancel', context='save_options'))
        buttons.accepted.connect(dialog.accept)
        buttons.rejected.connect(dialog.reject)
        layout.addWidget(buttons)
        dialog.resize(560, 240)
        if dialog.exec_() != QDialog.Accepted:
            return None
        return (False, False, illustrator.isChecked())

    metadata = QCheckBox(
        localize('Remove document metadata (title, author, software, dates and XMP)', context='save_options')
    )
    layout.addWidget(metadata)

    editing = None
    if not reader_mode:
        editing = QCheckBox(
            localize('Remove Leaflet object re-editing information', context='save_options')
        )
        layout.addWidget(editing)

    illustrator = None
    if show_illustrator:
        illustrator = QCheckBox(
            localize('Illustrator-compatible save (use current PDF content)', context='save_options')
        )
        illustrator.setObjectName("illustratorCompatibleSave")
        illustrator.setChecked(True)
        layout.addWidget(illustrator)

    rasterize = QCheckBox(
        localize('Save pages as images (non-editable)', context='save_options')
    )
    rasterize.setObjectName("saveAsImagePdf")
    if not allow_rasterize:
        rasterize.setEnabled(False)
        rasterize.setToolTip(localize(
            'Password-protected PDFs cannot be saved as images because their security settings must be preserved.',
            context='save_options',
        ))
    layout.addWidget(rasterize)

    dpi_row = QHBoxLayout()
    dpi_row.setContentsMargins(24, 0, 0, 0)
    dpi_label = QLabel(localize('Image resolution:', context='save_options'))
    dpi_combo = QComboBox()
    dpi_combo.setObjectName("saveAsImageDpi")
    dpi_combo.addItem(localize('150 DPI (smaller file)', context='save_options'), 150)
    dpi_combo.addItem(localize('200 DPI (recommended)', context='save_options'), 200)
    dpi_combo.addItem(localize('300 DPI (high quality)', context='save_options'), 300)
    dpi_combo.setCurrentIndex(1)
    dpi_label.setEnabled(False)
    dpi_combo.setEnabled(False)
    dpi_row.addWidget(dpi_label)
    dpi_row.addWidget(dpi_combo)
    dpi_row.addStretch(1)
    layout.addLayout(dpi_row)

    def _toggle_rasterize(checked):
        dpi_label.setEnabled(checked)
        dpi_combo.setEnabled(checked)
        if editing is not None:
            editing.setEnabled(not checked)
        if illustrator is not None:
            illustrator.setEnabled(not checked)

    rasterize.toggled.connect(_toggle_rasterize)

    parts = []
    if not reader_mode:
        parts.append(localize(
            'Removing Leaflet re-editing information preserves visible content, but Leaflet-added shapes lose their object editing information. Annotations and attachments are preserved.\n\n',
            context='save_options',
        ))
    if show_illustrator:
        parts.append(localize(
            'Illustrator-compatible saving removes its private editing data so reopening uses the current PDF content. Original AI layer/effect editing information is not preserved; this does not create an AI file or guarantee full Illustrator editability. Unchecking it preserves existing Illustrator data, which may reopen old pages or content.',
            context='save_options',
        ) + "\n\n")
    parts.append(localize(
        'Saving as images converts every page into a flat image PDF so text, annotations, and objects cannot be selected or edited. Saving to a new file keeps the open editable document unchanged.',
        context='save_options',
    ))
    hint = QLabel("".join(parts))
    hint.setWordWrap(True)
    layout.addWidget(hint)

    buttons = QDialogButtonBox(QDialogButtonBox.Save | QDialogButtonBox.Cancel)
    buttons.button(QDialogButtonBox.Save).setText(localize('Save', context='save_options'))
    buttons.button(QDialogButtonBox.Cancel).setText(localize('Cancel', context='save_options'))
    buttons.accepted.connect(dialog.accept)
    buttons.rejected.connect(dialog.reject)
    layout.addWidget(buttons)
    dialog.resize(560, 390 if not reader_mode else 340)
    if dialog.exec_() != QDialog.Accepted:
        return None
    use_rasterize = rasterize.isChecked()
    return (
        metadata.isChecked(),
        False if (reader_mode or use_rasterize or editing is None) else editing.isChecked(),
        None if (illustrator is None or use_rasterize) else illustrator.isChecked(),
        int(dpi_combo.currentData()) if use_rasterize else None,
    )
