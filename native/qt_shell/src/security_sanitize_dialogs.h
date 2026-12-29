#pragma once

#include "fluent_theme.h"
#include "i18n.h"
#include "pdf_bridge.h"
#include "pdf_tools_dialogs.h"

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>

inline QString showPdfSanitizeDialog(QWidget* parent, const QString& pdfPath, bool darkTheme) {
    if (pdfPath.isEmpty()) return {};
    QDialog dlg(parent);
    dlg.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    dlg.setWindowTitle(trKo("제출 전 개인정보 정리"));
    dlg.resize(440, 260);
    applyWindowDarkTitleBar(&dlg, darkTheme);

    auto* root = new QVBoxLayout(&dlg);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    auto* desc = new QLabel(
        trKo("원본은 보존하고 선택한 숨은 정보·주석·스크립트를 제거한 새 PDF로 저장합니다."), &dlg);
    desc->setWordWrap(true);
    desc->setProperty("role", QStringLiteral("secondary"));
    root->addWidget(desc);

    auto* rmMeta = new QCheckBox(trKo("문서 메타데이터 제거 (작성자·제목·XMP 등)"), &dlg);
    auto* rmEdit = new QCheckBox(trKo("숨은 편집 데이터 제거 (PieceInfo·Illustrator 등)"), &dlg);
    auto* rmAnnots = new QCheckBox(trKo("모든 주석·메모·하이라이트 제거"), &dlg);
    auto* rmAttach = new QCheckBox(trKo("첨부 파일 및 JavaScript 제거"), &dlg);
    for (auto* chk : {rmMeta, rmEdit, rmAnnots, rmAttach}) {
        chk->setChecked(true);
        root->addWidget(chk);
    }

    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    bb->button(QDialogButtonBox::Ok)->setText(trKo("정리해서 저장..."));
    bb->button(QDialogButtonBox::Ok)->setProperty("accent", true);
    bb->button(QDialogButtonBox::Cancel)->setText(trKo("취소"));
    QObject::connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    root->addWidget(bb);

    if (dlg.exec() != QDialog::Accepted) return {};

    const QFileInfo fi(pdfPath);
    const QString suggested = fi.dir().filePath(fi.completeBaseName() + QStringLiteral("_sanitized.pdf"));
    QString dest = QFileDialog::getSaveFileName(
        parent, trKo("정리된 PDF 저장"), suggested, trKo("PDF 파일 (*.pdf)"));
    if (dest.isEmpty()) return {};
    if (!dest.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive)) dest += QStringLiteral(".pdf");
    if (QFileInfo(dest) == fi) {
        QMessageBox::warning(parent, trKo("제출 전 개인정보 정리"), trKo("원본과 다른 파일을 선택하세요."));
        return {};
    }

    QJsonObject req{
        {QStringLiteral("tool"), QStringLiteral("sanitize")},
        {QStringLiteral("source"), pdfPath},
        {QStringLiteral("output"), dest},
        {QStringLiteral("remove_metadata"), rmMeta->isChecked()},
        {QStringLiteral("remove_editing_data"), rmEdit->isChecked()},
        {QStringLiteral("remove_annotations"), rmAnnots->isChecked()},
        {QStringLiteral("remove_attachments_scripts"), rmAttach->isChecked()},
    };
    const QString curPw = PdfBridge::instance().passwordFor(pdfPath);
    if (!curPw.isEmpty()) req.insert(QStringLiteral("password"), curPw);

    QJsonObject reply;
    QString err;
    if (!runEditorWorkerSync(parent, req, &reply, &err, 120000)) {
        QMessageBox::warning(parent, trKo("제출 전 개인정보 정리"), err);
        return {};
    }
    const int removed = reply.value(QStringLiteral("removed_annotations")).toInt(0);
    QMessageBox::information(
        parent, trKo("제출 전 개인정보 정리"),
        trKo("개인정보 정리를 완료했습니다 (제거된 주석: %1건).").arg(removed));
    return dest;
}
