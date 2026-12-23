#pragma once

#include "pdf_bridge.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>
#include <functional>

inline void showAnnotationManagerDialog(
    QWidget* parent,
    const QString& pdfPath,
    int pageCount,
    const std::function<void(int pageIndex, const QRectF& rect)>& onJump,
    const std::function<void(const QJsonArray& ops, const QString& statusMsg)>& onEdit) {
    QDialog dialog(parent);
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    dialog.setWindowTitle(QStringLiteral("주석 관리"));
    dialog.resize(520, 420);

    auto* layout = new QVBoxLayout(&dialog);
    auto* summaryLabel = new QLabel(&dialog);
    layout->addWidget(summaryLabel);

    auto* list = new QListWidget(&dialog);
    layout->addWidget(list, 1);

    QVector<PdfAnnot> items;
    auto reloadList = [&]() {
        items.clear();
        list->clear();
        for (int p = 0; p < pageCount; ++p) {
            const QVector<PdfAnnot> pageAnnots = PdfBridge::instance().pageAnnots(pdfPath, p);
            for (const PdfAnnot& a : pageAnnots) {
                items.append(a);
                QString kind = QStringLiteral("주석");
                if (a.type == QStringLiteral("highlight")) kind = QStringLiteral("하이라이트");
                else if (a.type == QStringLiteral("note")) kind = QStringLiteral("메모");
                else if (a.type == QStringLiteral("underline")) kind = QStringLiteral("밑줄");
                else if (a.type == QStringLiteral("strikeout")) kind = QStringLiteral("취소선");
                else if (a.type == QStringLiteral("freetext")) kind = QStringLiteral("텍스트");
                const QString preview = a.contents.simplified().left(80);
                const QString label = preview.isEmpty()
                                          ? QStringLiteral("p.%1 · %2").arg(p + 1).arg(kind)
                                          : QStringLiteral("p.%1 · %2 · %3").arg(p + 1).arg(kind, preview);
                auto* row = new QListWidgetItem(label, list);
                row->setData(Qt::UserRole, static_cast<int>(items.size()) - 1);
            }
        }
        if (items.isEmpty()) {
            summaryLabel->setText(QStringLiteral("이 문서에 저장된 주석이 없습니다."));
        } else {
            summaryLabel->setText(QStringLiteral("주석 %1개").arg(items.size()));
            list->setCurrentRow(0);
        }
    };

    auto* btnRow = new QHBoxLayout();
    auto* jumpBtn = new QPushButton(QStringLiteral("이동"), &dialog);
    auto* editBtn = new QPushButton(QStringLiteral("내용 수정"), &dialog);
    auto* deleteBtn = new QPushButton(QStringLiteral("삭제"), &dialog);
    auto* closeBtn = new QPushButton(QStringLiteral("닫기"), &dialog);
    btnRow->addWidget(jumpBtn);
    btnRow->addWidget(editBtn);
    btnRow->addWidget(deleteBtn);
    btnRow->addStretch(1);
    btnRow->addWidget(closeBtn);
    layout->addLayout(btnRow);

    auto selectedAnnot = [&]() -> const PdfAnnot* {
        auto* row = list->currentItem();
        if (!row) return nullptr;
        const int idx = row->data(Qt::UserRole).toInt();
        if (idx < 0 || idx >= items.size()) return nullptr;
        return &items[idx];
    };

    auto syncButtons = [&]() {
        const PdfAnnot* a = selectedAnnot();
        jumpBtn->setEnabled(a != nullptr);
        editBtn->setEnabled(a != nullptr && a->xref > 0 && a->type == QStringLiteral("note"));
        deleteBtn->setEnabled(a != nullptr && a->xref > 0);
    };

    QObject::connect(list, &QListWidget::currentRowChanged, &dialog, [&](int) { syncButtons(); });
    QObject::connect(jumpBtn, &QPushButton::clicked, &dialog, [&]() {
        if (const PdfAnnot* a = selectedAnnot()) {
            if (onJump) onJump(a->pageIndex, a->rect);
        }
    });
    QObject::connect(list, &QListWidget::itemDoubleClicked, &dialog, [&](QListWidgetItem*) {
        if (const PdfAnnot* a = selectedAnnot()) {
            if (onJump) onJump(a->pageIndex, a->rect);
        }
    });
    QObject::connect(editBtn, &QPushButton::clicked, &dialog, [&]() {
        const PdfAnnot* a = selectedAnnot();
        if (!a || a->xref <= 0) return;
        bool ok = false;
        const QString next = QInputDialog::getMultiLineText(
            &dialog, QStringLiteral("메모 수정"), QStringLiteral("메모 내용"), a->contents, &ok);
        if (!ok || next == a->contents) return;
        QJsonArray ops;
        ops.append(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("edit_note")},
            {QStringLiteral("page"), a->pageIndex},
            {QStringLiteral("xref"), a->xref},
            {QStringLiteral("text"), next},
        });
        if (onEdit) {
            onEdit(ops, QStringLiteral("메모를 수정했습니다."));
        }
        reloadList();
        syncButtons();
    });
    QObject::connect(deleteBtn, &QPushButton::clicked, &dialog, [&]() {
        const PdfAnnot* a = selectedAnnot();
        if (!a || a->xref <= 0) return;
        if (QMessageBox::question(
                &dialog, QStringLiteral("주석 삭제"),
                QStringLiteral("선택한 주석을 삭제할까요?")) != QMessageBox::Yes) {
            return;
        }
        QJsonArray ops;
        ops.append(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("delete_annot")},
            {QStringLiteral("page"), a->pageIndex},
            {QStringLiteral("xref"), a->xref},
        });
        if (onEdit) {
            onEdit(ops, QStringLiteral("주석을 삭제했습니다."));
        }
        reloadList();
        syncButtons();
    });
    QObject::connect(closeBtn, &QPushButton::clicked, &dialog, &QDialog::accept);

    reloadList();
    syncButtons();
    dialog.exec();
}
