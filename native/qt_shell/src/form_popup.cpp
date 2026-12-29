#include "form_popup.h"
#include "i18n.h"

#include <QApplication>
#include <QCloseEvent>
#include <QComboBox>
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QStyle>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>

namespace {

class FormPopupFrame : public QFrame {
public:
    explicit FormPopupFrame(QWidget* parent = nullptr)
        : QFrame(parent, Qt::Popup | Qt::FramelessWindowHint) {
        setAttribute(Qt::WA_DeleteOnClose, true);
        setFrameShape(QFrame::StyledPanel);
    }

    std::function<void()> onCloseCommit;
    bool committed = false;
    bool cancelled = false;

protected:
    void closeEvent(QCloseEvent* event) override {
        if (!committed && !cancelled && onCloseCommit) {
            committed = true;
            hide();
            onCloseCommit();
        }
        QFrame::closeEvent(event);
    }
};

class PopupKeyFilter : public QObject {
public:
    std::function<void()> onAccept;
    std::function<void()> onCancel;
    bool acceptOnCtrlEnter = false;

    explicit PopupKeyFilter(QObject* parent = nullptr) : QObject(parent) {}

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() == QEvent::KeyPress) {
            auto* ke = static_cast<QKeyEvent*>(event);
            if (ke->key() == Qt::Key_Escape) {
                if (onCancel) onCancel();
                return true;
            }
            if (acceptOnCtrlEnter &&
                (ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) &&
                (ke->modifiers() & Qt::ControlModifier)) {
                if (onAccept) onAccept();
                return true;
            }
        }
        return QObject::eventFilter(watched, event);
    }
};

QPoint clampPopupPosition(const QRect& anchor, const QSize& size, QWidget* ref) {
    QScreen* screen = ref ? ref->screen() : QApplication::primaryScreen();
    if (!screen) screen = QApplication::primaryScreen();
    const QRect avail = screen ? screen->availableGeometry() : QRect(0, 0, 1920, 1080);
    int x = anchor.left();
    int y = anchor.top();
    if (x + size.width() > avail.right() - 8) {
        x = avail.right() - size.width() - 8;
    }
    if (x < avail.left() + 8) x = avail.left() + 8;
    if (y + size.height() > avail.bottom() - 8) {
        y = std::max(avail.top() + 8, anchor.top() - size.height());
    }
    if (y < avail.top() + 8) y = avail.top() + 8;
    return QPoint(x, y);
}

QJsonObject buildFieldOp(const PdfFormWidget& widget, const QString& newValue) {
    return QJsonObject{
        {QStringLiteral("action"), QStringLiteral("set_form_field")},
        {QStringLiteral("page"), widget.pageIndex},
        {QStringLiteral("xref"), widget.xref},
        {QStringLiteral("name"), widget.name},
        {QStringLiteral("value"), newValue},
    };
}

} // namespace

QVector<PdfFormWidget> parseFormWidgetsJson(const QJsonArray& arr) {
    QVector<PdfFormWidget> out;
    out.reserve(arr.size());
    for (const auto& v : arr) {
        const QJsonObject o = v.toObject();
        const QJsonArray r = o.value(QStringLiteral("rect")).toArray();
        if (r.size() < 4) continue;
        PdfFormWidget w;
        w.pageIndex = o.value(QStringLiteral("page")).toInt(0);
        w.xref = o.value(QStringLiteral("xref")).toInt(0);
        w.name = o.value(QStringLiteral("name")).toString();
        w.label = o.value(QStringLiteral("label")).toString();
        w.type = o.value(QStringLiteral("type")).toString();
        w.rect = QRectF(
            QPointF(r[0].toDouble(), r[1].toDouble()),
            QPointF(r[2].toDouble(), r[3].toDouble())).normalized();
        w.value = o.value(QStringLiteral("value")).toString();
        w.onState = o.value(QStringLiteral("on_state")).toString(QStringLiteral("Yes"));
        w.checked = o.value(QStringLiteral("checked")).toBool(false);
        w.readonly = o.value(QStringLiteral("readonly")).toBool(false);
        w.required = o.value(QStringLiteral("required")).toBool(false);
        w.multiline = o.value(QStringLiteral("multiline")).toBool(false);
        w.password = o.value(QStringLiteral("password")).toBool(false);
        w.editableCombo = o.value(QStringLiteral("editable_combo")).toBool(false);
        w.multiselect = o.value(QStringLiteral("multiselect")).toBool(false);
        w.maxLen = o.value(QStringLiteral("max_len")).toInt(0);
        for (const auto& ov : o.value(QStringLiteral("options")).toArray()) {
            w.options.append(ov.toString());
        }
        for (const auto& ov : o.value(QStringLiteral("export_options")).toArray()) {
            w.exportOptions.append(ov.toString());
        }
        out.append(w);
    }
    return out;
}

void showFormFieldPopup(
    QWidget* parent,
    const PdfFormWidget& widget,
    const QRect& globalRect,
    bool darkTheme,
    std::function<void(const QJsonObject& op)> onCommit) {
    if (!onCommit || widget.readonly) return;

    auto* popup = new FormPopupFrame(parent);
    const QString bg = darkTheme ? QStringLiteral("#23252A") : QStringLiteral("#FFFFFF");
    const QString fg = darkTheme ? QStringLiteral("#F3F4F6") : QStringLiteral("#18181B");
    const QString border = darkTheme ? QStringLiteral("#4B5563") : QStringLiteral("#2563EB");
    const QString sub = darkTheme ? QStringLiteral("#9CA3AF") : QStringLiteral("#6B7280");
    const QString inputBg = darkTheme ? QStringLiteral("#18191D") : QStringLiteral("#FFFFFF");
    popup->setStyleSheet(QStringLiteral(
        "QFrame { background: %1; border: 1.5px solid %3; border-radius: 6px; }"
        "QLabel { color: %4; border: none; background: transparent; font-size: 11px; }"
        "QLineEdit, QPlainTextEdit, QComboBox, QListWidget { background: %5; color: %2; border: 1px solid %3; border-radius: 4px; padding: 3px 6px; }"
        "QPushButton { padding: 3px 10px; border-radius: 4px; }")
        .arg(bg, fg, border, sub, inputBg));

    auto* layout = new QVBoxLayout(popup);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(4);

    const QString caption = !widget.label.isEmpty() ? widget.label : widget.name;
    if (!caption.isEmpty()) {
        auto* lbl = new QLabel(caption, popup);
        layout->addWidget(lbl);
    }

    QPointer<FormPopupFrame> safePopup(popup);
    auto finishCommit = [safePopup, widget, onCommit](const QString& newVal, bool onlyIfChanged) {
        if (!safePopup) return;
        safePopup->committed = true;
        safePopup->hide();
        if (!onlyIfChanged || newVal != widget.value) {
            onCommit(buildFieldOp(widget, newVal));
        }
        safePopup->close();
    };
    auto cancelPopup = [safePopup]() {
        if (!safePopup) return;
        safePopup->cancelled = true;
        safePopup->close();
    };

    int targetW = std::clamp(globalRect.width() + 24, 180, 420);
    int targetH = 68;

    if (widget.type == QLatin1String("text") && widget.multiline) {
        targetW = std::clamp(globalRect.width() + 24, 240, 480);
        targetH = std::clamp(globalRect.height() + 56, 130, 300);
        auto* edit = new QPlainTextEdit(popup);
        edit->setPlainText(widget.value);
        if (widget.maxLen > 0) {
            const int maxLen = widget.maxLen;
            QObject::connect(edit, &QPlainTextEdit::textChanged, popup, [edit, maxLen]() {
                const QString cur = edit->toPlainText();
                if (cur.size() > maxLen) {
                    const int pos = std::min(edit->textCursor().position(), maxLen);
                    edit->blockSignals(true);
                    edit->setPlainText(cur.left(maxLen));
                    QTextCursor tc = edit->textCursor();
                    tc.setPosition(pos);
                    edit->setTextCursor(tc);
                    edit->blockSignals(false);
                }
            });
        }
        layout->addWidget(edit, 1);

        auto* footer = new QHBoxLayout();
        footer->setSpacing(6);
        auto* hint = new QLabel(trKo("Ctrl+Enter 저장"), popup);
        auto* okBtn = new QPushButton(trKo("적용"), popup);
        okBtn->setProperty("accent", true);
        auto* cancelBtn = new QPushButton(trKo("취소"), popup);
        footer->addWidget(hint, 1);
        footer->addWidget(cancelBtn);
        footer->addWidget(okBtn);
        layout->addLayout(footer);

        auto* filter = new PopupKeyFilter(edit);
        filter->acceptOnCtrlEnter = true;
        filter->onAccept = [edit, finishCommit]() { finishCommit(edit->toPlainText(), true); };
        filter->onCancel = cancelPopup;
        edit->installEventFilter(filter);

        QObject::connect(okBtn, &QPushButton::clicked, popup, [edit, finishCommit]() {
            finishCommit(edit->toPlainText(), true);
        });
        QObject::connect(cancelBtn, &QPushButton::clicked, popup, cancelPopup);
        popup->onCloseCommit = [edit, widget, onCommit]() {
            const QString val = edit->toPlainText();
            if (val != widget.value) {
                onCommit(buildFieldOp(widget, val));
            }
        };

        popup->resize(targetW, targetH);
        popup->move(clampPopupPosition(globalRect, popup->size(), parent));
        popup->show();
        edit->setFocus(Qt::PopupFocusReason);
        return;
    }

    if (widget.type == QLatin1String("combobox")) {
        auto* combo = new QComboBox(popup);
        combo->setEditable(widget.editableCombo);
        combo->addItems(widget.options);
        if (!widget.value.isEmpty()) {
            const int idx = combo->findText(widget.value);
            if (idx >= 0) {
                combo->setCurrentIndex(idx);
            } else if (widget.editableCombo) {
                combo->setEditText(widget.value);
            } else if (!widget.exportOptions.isEmpty()) {
                const int eidx = widget.exportOptions.indexOf(widget.value);
                if (eidx >= 0 && eidx < combo->count()) combo->setCurrentIndex(eidx);
            }
        }
        layout->addWidget(combo);
        targetH = caption.isEmpty() ? 46 : 68;

        auto* filter = new PopupKeyFilter(combo);
        filter->onCancel = cancelPopup;
        combo->installEventFilter(filter);

        QObject::connect(combo, qOverload<int>(&QComboBox::activated), popup, [combo, widget, finishCommit](int idx) {
            QString val = combo->itemText(idx);
            if (idx >= 0 && idx < widget.exportOptions.size() && !widget.exportOptions[idx].isEmpty()) {
                val = widget.exportOptions[idx];
            }
            finishCommit(val, false);
        });
        if (widget.editableCombo && combo->lineEdit()) {
            QObject::connect(combo->lineEdit(), &QLineEdit::returnPressed, popup, [combo, finishCommit]() {
                finishCommit(combo->currentText(), false);
            });
            popup->onCloseCommit = [combo, widget, onCommit]() {
                const QString val = combo->currentText();
                if (val != widget.value) {
                    onCommit(buildFieldOp(widget, val));
                }
            };
        }

        popup->resize(targetW, targetH);
        popup->move(clampPopupPosition(globalRect, popup->size(), parent));
        popup->show();
        combo->setFocus(Qt::PopupFocusReason);
        QTimer::singleShot(0, combo, [combo]() {
            if (combo->isVisible()) combo->showPopup();
        });
        return;
    }

    if (widget.type == QLatin1String("listbox")) {
        auto* list = new QListWidget(popup);
        list->addItems(widget.options);
        if (widget.multiselect) {
            list->setSelectionMode(QAbstractItemView::MultiSelection);
            const QStringList selectedVals = widget.value.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
            for (int i = 0; i < widget.options.size(); ++i) {
                const QString exp = (i < widget.exportOptions.size()) ? widget.exportOptions[i] : widget.options[i];
                if (selectedVals.contains(widget.options[i]) || selectedVals.contains(exp) ||
                    widget.options[i] == widget.value || exp == widget.value) {
                    list->item(i)->setSelected(true);
                }
            }
            layout->addWidget(list, 1);
            auto* footer = new QHBoxLayout();
            footer->setSpacing(6);
            auto* okBtn = new QPushButton(trKo("적용"), popup);
            okBtn->setProperty("accent", true);
            auto* cancelBtn = new QPushButton(trKo("취소"), popup);
            footer->addStretch(1);
            footer->addWidget(cancelBtn);
            footer->addWidget(okBtn);
            layout->addLayout(footer);
            targetH = std::clamp(static_cast<int>(widget.options.size()) * 24 + 76, 120, 260);

            auto* filter = new PopupKeyFilter(list);
            filter->onCancel = cancelPopup;
            list->installEventFilter(filter);

            QObject::connect(cancelBtn, &QPushButton::clicked, popup, cancelPopup);
            QObject::connect(okBtn, &QPushButton::clicked, popup, [safePopup, list, widget, onCommit]() {
                if (!safePopup) return;
                QJsonArray vals;
                for (int i = 0; i < list->count(); ++i) {
                    if (!list->item(i)->isSelected()) continue;
                    QString v = list->item(i)->text();
                    if (i < widget.exportOptions.size() && !widget.exportOptions[i].isEmpty()) {
                        v = widget.exportOptions[i];
                    }
                    vals.append(v);
                }
                safePopup->committed = true;
                safePopup->hide();
                QJsonObject op = buildFieldOp(widget, QString());
                op.insert(QStringLiteral("values"), vals);
                onCommit(op);
                safePopup->close();
            });
            popup->resize(targetW, targetH);
            popup->move(clampPopupPosition(globalRect, popup->size(), parent));
            popup->show();
            list->setFocus(Qt::PopupFocusReason);
            return;
        }
        for (int i = 0; i < widget.options.size(); ++i) {
            const QString exp = (i < widget.exportOptions.size()) ? widget.exportOptions[i] : widget.options[i];
            if (widget.options[i] == widget.value || exp == widget.value) {
                list->setCurrentRow(i);
                break;
            }
        }
        layout->addWidget(list);
        targetH = std::clamp(static_cast<int>(widget.options.size()) * 24 + 44, 90, 220);

        auto* filter = new PopupKeyFilter(list);
        filter->onCancel = cancelPopup;
        list->installEventFilter(filter);

        QObject::connect(list, &QListWidget::itemClicked, popup, [list, widget, finishCommit](QListWidgetItem* item) {
            const int row = list->row(item);
            QString val = item ? item->text() : QString();
            if (row >= 0 && row < widget.exportOptions.size() && !widget.exportOptions[row].isEmpty()) {
                val = widget.exportOptions[row];
            }
            finishCommit(val, false);
        });

        popup->resize(targetW, targetH);
        popup->move(clampPopupPosition(globalRect, popup->size(), parent));
        popup->show();
        list->setFocus(Qt::PopupFocusReason);
        return;
    }

    // Default: single-line text field
    auto* edit = new QLineEdit(widget.value, popup);
    if (widget.maxLen > 0) edit->setMaxLength(widget.maxLen);
    if (widget.password) edit->setEchoMode(QLineEdit::Password);
    edit->selectAll();
    layout->addWidget(edit);
    targetH = caption.isEmpty() ? 46 : 68;

    auto* filter = new PopupKeyFilter(edit);
    filter->onCancel = cancelPopup;
    edit->installEventFilter(filter);

    QObject::connect(edit, &QLineEdit::returnPressed, popup, [edit, finishCommit]() {
        finishCommit(edit->text(), true);
    });
    popup->onCloseCommit = [edit, widget, onCommit]() {
        const QString val = edit->text();
        if (val != widget.value) {
            onCommit(buildFieldOp(widget, val));
        }
    };

    popup->resize(targetW, targetH);
    popup->move(clampPopupPosition(globalRect, popup->size(), parent));
    popup->show();
    edit->setFocus(Qt::PopupFocusReason);
}
