#pragma once
#include "fluent_theme.h"
#include "main_window.h"
#include "page_organizer_dialog.h"
#include "pdf_tools_dialogs.h"
#include "scene_service.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QSaveFile>
#include <QShortcut>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QToolBar>
#include <QVBoxLayout>
#include <functional>
#include <limits>

class EditDialog final : public QDialog {
public:
    using QDialog::QDialog;
    bool dirty = false;
    bool busy = false;
    QString recoveryPath;
    void reject() override {
        if (busy) return;
        if (dirty) {
            const auto btn = QMessageBox::question(
                this, QStringLiteral("PDF 편집"),
                QStringLiteral("저장하지 않은 변경 사항을 버릴까요?"));
            if (btn != QMessageBox::Yes) return;
        }
        if (!recoveryPath.isEmpty()) {
            QFile::remove(recoveryPath);
        }
        QDialog::reject();
    }
};

inline QString editorRecoveryPathFor(const QString& pdfPath) {
    const QString local = qEnvironmentVariable("LOCALAPPDATA");
    QString base = local.isEmpty()
                       ? QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
                       : (local + QStringLiteral("/sPDF"));
    const QString dir = base + QStringLiteral("/recovery");
    QDir().mkpath(dir);
    const QByteArray hash = QCryptographicHash::hash(
        QFileInfo(pdfPath).absoluteFilePath().toLower().toUtf8(),
        QCryptographicHash::Sha256).toHex();
    return dir + QLatin1Char('/') + QString::fromLatin1(hash) + QStringLiteral(".json");
}

inline void writeEditorRecovery(const QString& recoveryPath, const QString& pdfPath, const QJsonArray& ops) {
    if (recoveryPath.isEmpty()) return;
    if (ops.isEmpty()) {
        QFile::remove(recoveryPath);
        return;
    }
    QSaveFile out(recoveryPath);
    if (!out.open(QIODevice::WriteOnly)) return;
    const QJsonObject obj{
        {QStringLiteral("source"), QFileInfo(pdfPath).absoluteFilePath()},
        {QStringLiteral("operations"), ops},
    };
    out.write(QJsonDocument(obj).toJson(QJsonDocument::Compact));
    out.commit();
}

inline void editPdf(
    QWidget* parent,
    const QString& path,
    bool darkTheme = false,
    const std::function<void()>& onSavedInPlace = nullptr) {
    QTemporaryDir tmp;
    EditDialog dialog(parent);
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    dialog.resize(1180, 820);
    dialog.setWindowTitle(QStringLiteral("PDF 편집 · ") + QFileInfo(path).fileName());
    dialog.recoveryPath = editorRecoveryPathFor(path);
    applyWindowDarkTitleBar(&dialog, darkTheme);

    auto warn = [&](const QString& message) {
        QMessageBox::warning(&dialog, QStringLiteral("PDF 편집"), message);
    };
    const QString source = tmp.filePath(QStringLiteral("original.pdf"));
    if (!tmp.isValid() || !QFile::copy(path, source)) {
        return warn(QStringLiteral("작업 복사본을 만들 수 없습니다."));
    }

    auto* layout = new QVBoxLayout(&dialog);
    auto* bar = new QToolBar(&dialog);
    bar->setMovable(false);
    layout->addWidget(bar);

    auto* modeHint = new QLabel(QString(), &dialog);
    modeHint->setVisible(false);
    modeHint->setContentsMargins(10, 4, 10, 4);
    modeHint->setStyleSheet(darkTheme
        ? QStringLiteral("background:#1E293B; color:#E2E8F0; border-bottom:1px solid #334155;")
        : QStringLiteral("background:#EFF6FF; color:#1E3A8A; border-bottom:1px solid #BFDBFE;"));
    layout->addWidget(modeHint);

    SceneService service(nullptr);
    ReaderTab reader(&service, 200, false, false, false, &dialog);
    layout->addWidget(&reader);
    QString error;
    if (!reader.openPath(source, &error)) {
        return warn(error);
    }

    QJsonArray history;
    QJsonArray saved;
    int cursor = 0;
    int revision = 0;
    QString current = source;

    auto prefix = [&](int n) {
        QJsonArray ops;
        for (int i = 0; i < n && i < history.size(); ++i) ops.append(history.at(i));
        return ops;
    };

    auto targetPagesFor = [&](int page, int count, bool allPages) {
        QJsonArray arr;
        if (allPages) {
            for (int i = 0; i < count; ++i) arr.append(i);
        } else {
            arr.append(page);
        }
        return arr;
    };

    std::function<void(QJsonArray, int, bool)> runEdit = [&](QJsonArray ops, int target, bool append) {
        const ReadingPosition savedView = reader.captureViewState();
        const QString output = tmp.filePath(QString::number(++revision) + QStringLiteral(".pdf"));
        dialog.busy = true;
        bar->setEnabled(false);
        QJsonObject reply;
        QString err;
        const bool ok = runEditorWorkerSync(&dialog, QJsonObject{
            {QStringLiteral("source"), source},
            {QStringLiteral("operations"), ops},
            {QStringLiteral("output"), output},
        }, &reply, &err);
        dialog.busy = false;
        bar->setEnabled(true);
        if (!ok) {
            return warn(err);
        }
        if (!reader.openPath(output, &error)) {
            return warn(error);
        }
        reader.applyViewState(savedView);
        reader.canvas()->goToPage(qBound(0, target, reader.canvas()->pageCount() - 1));
        if (current != source) QFile::remove(current);
        current = output;
        if (append) history = ops;
        cursor = static_cast<int>(ops.size());
        dialog.dirty = (ops != saved);
        if (dialog.dirty) {
            writeEditorRecovery(dialog.recoveryPath, path, ops);
        } else {
            QFile::remove(dialog.recoveryPath);
        }
    };

    auto saveInPlace = [&]() {
        const QJsonArray ops = prefix(cursor);
        QJsonObject reply;
        QString err;
        dialog.busy = true;
        bar->setEnabled(false);
        const bool ok = runEditorWorkerSync(&dialog, QJsonObject{
            {QStringLiteral("source"), path},
            {QStringLiteral("in_place"), true},
            {QStringLiteral("operations"), ops},
        }, &reply, &err);
        dialog.busy = false;
        bar->setEnabled(true);
        if (!ok) {
            warn(err);
            return;
        }
        saved = ops;
        dialog.dirty = false;
        QFile::remove(dialog.recoveryPath);
        if (onSavedInPlace) onSavedInPlace();
        QMessageBox::information(&dialog, QStringLiteral("PDF 편집"), QStringLiteral("문서를 저장했습니다."));
    };

    auto saveAs = [&]() {
        QString dest = QFileDialog::getSaveFileName(
            &dialog, QStringLiteral("다른 이름으로 저장"), {}, QStringLiteral("PDF (*.pdf)"));
        if (dest.isEmpty()) return;
        if (!dest.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive)) dest += QStringLiteral(".pdf");
        if (QFileInfo(dest) == QFileInfo(path)) {
            return warn(QStringLiteral("원본과 다른 파일을 선택하세요."));
        }
        QFile src(current);
        QSaveFile dst(dest);
        if (!src.open(QIODevice::ReadOnly) || !dst.open(QIODevice::WriteOnly)) {
            return warn(QStringLiteral("저장할 수 없습니다."));
        }
        while (!src.atEnd()) {
            const auto block = src.read(1048576);
            if (block.isEmpty() || dst.write(block) != block.size()) {
                return warn(QStringLiteral("복사 오류"));
            }
        }
        if (!dst.commit()) {
            return warn(dst.errorString());
        }
        saved = prefix(cursor);
        dialog.dirty = false;
        QFile::remove(dialog.recoveryPath);
    };

    auto addBtn = [&](const QString& title, const std::function<void()>& fn) {
        QObject::connect(bar->addAction(title), &QAction::triggered, &dialog, fn);
    };

    addBtn(QStringLiteral("저장 (Ctrl+S)"), saveInPlace);
    addBtn(QStringLiteral("다른 이름으로 저장"), saveAs);
    addBtn(QStringLiteral("옵션 저장..."), [&]() {
        showSaveOptionsDialog(&dialog, source, prefix(cursor));
    });
    bar->addSeparator();
    addBtn(QStringLiteral("실행 취소"), [&]() {
        if (cursor > 0) runEdit(prefix(cursor - 1), reader.canvas()->currentPage(), false);
    });
    addBtn(QStringLiteral("다시 실행"), [&]() {
        if (cursor < history.size()) runEdit(prefix(cursor + 1), reader.canvas()->currentPage(), false);
    });
    bar->addSeparator();

    addBtn(QStringLiteral("페이지 구성기..."), [&]() {
        showPageOrganizerDialog(&dialog, current, reader.canvas()->pageCount(), darkTheme, [&]() {
            QString err;
            reader.openPath(current, &err);
        });
    });

    auto openCropDialog = [&](int page, double initL, double initT, double initR, double initB) {
        QDialog d(&dialog);
        d.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
        d.setWindowTitle(QStringLiteral("여백 자르기"));
        auto* f = new QFormLayout(&d);
        auto* leftSpin = new QDoubleSpinBox(&d);
        auto* topSpin = new QDoubleSpinBox(&d);
        auto* rightSpin = new QDoubleSpinBox(&d);
        auto* bottomSpin = new QDoubleSpinBox(&d);
        const double vals[4] = {initL, initT, initR, initB};
        QDoubleSpinBox* spins[4] = {leftSpin, topSpin, rightSpin, bottomSpin};
        for (int i = 0; i < 4; ++i) {
            spins[i]->setRange(0.0, 48.0);
            spins[i]->setDecimals(1);
            spins[i]->setValue(qBound(0.0, vals[i], 48.0));
            spins[i]->setSuffix(QStringLiteral(" %"));
        }
        auto* allChk = new QCheckBox(QStringLiteral("모든 페이지에 적용"), &d);
        f->addRow(QStringLiteral("왼쪽 제거"), leftSpin);
        f->addRow(QStringLiteral("위쪽 제거"), topSpin);
        f->addRow(QStringLiteral("오른쪽 제거"), rightSpin);
        f->addRow(QStringLiteral("아래쪽 제거"), bottomSpin);
        f->addRow(allChk);
        auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
        QObject::connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
        QObject::connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
        f->addRow(bb);
        if (d.exec() != QDialog::Accepted) return;
        const double f0 = leftSpin->value() / 100.0;
        const double f1 = topSpin->value() / 100.0;
        const double f2 = 1.0 - rightSpin->value() / 100.0;
        const double f3 = 1.0 - bottomSpin->value() / 100.0;
        if (f0 >= f2 || f1 >= f3) {
            return warn(QStringLiteral("자를 여백이 너무 큽니다."));
        }
        QJsonArray ops = prefix(cursor);
        ops.append(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("crop_pages")},
            {QStringLiteral("pages"), targetPagesFor(page, reader.canvas()->pageCount(), allChk->isChecked())},
            {QStringLiteral("fractions"), QJsonArray{f0, f1, f2, f3}},
        });
        runEdit(ops, page, true);
    };

    auto openReplaceDialog = [&](int page, int idx, const QJsonObject& obj) {
        const QString original = obj.value(QStringLiteral("text")).toString();
        const double origSize = obj.value(QStringLiteral("size")).toDouble(12.0);
        const bool isScanned = obj.value(QStringLiteral("is_scanned")).toBool(false);

        QDialog d(&dialog);
        d.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
        d.setWindowTitle(QStringLiteral("텍스트 수정"));
        auto* f = new QFormLayout(&d);
        auto* textEdit = new QLineEdit(original, &d);
        auto* sizeSpin = new QDoubleSpinBox(&d);
        sizeSpin->setRange(4.0, 200.0);
        sizeSpin->setValue(origSize);
        sizeSpin->setSuffix(QStringLiteral(" pt"));
        auto* cleanBgChk = new QCheckBox(QStringLiteral("스캔본 배경 정리 (주변 배경색으로 기존 이미지 글자 덮기)"), &d);
        cleanBgChk->setChecked(isScanned);
        f->addRow(QStringLiteral("새 내용"), textEdit);
        f->addRow(QStringLiteral("글자 크기"), sizeSpin);
        f->addRow(cleanBgChk);
        auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
        QObject::connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
        QObject::connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
        f->addRow(bb);
        if (d.exec() != QDialog::Accepted) return;
        if (textEdit->text() == original && qAbs(sizeSpin->value() - origSize) < 0.05 &&
            cleanBgChk->isChecked() == isScanned && !isScanned) {
            return;
        }
        QJsonArray ops = prefix(cursor);
        ops.append(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("replace")},
            {QStringLiteral("page"), page},
            {QStringLiteral("index"), idx},
            {QStringLiteral("original"), original},
            {QStringLiteral("text"), textEdit->text()},
            {QStringLiteral("size"), sizeSpin->value()},
            {QStringLiteral("clean_background"), cleanBgChk->isChecked()},
        });
        runEdit(ops, page, true);
    };

    auto openAddTextAtDialog = [&](int page, double x, double y) {
        QDialog d(&dialog);
        d.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
        d.setWindowTitle(QStringLiteral("텍스트 추가"));
        auto* f = new QFormLayout(&d);
        auto* textEdit = new QLineEdit(&d);
        auto* sizeSpin = new QSpinBox(&d);
        sizeSpin->setRange(4, 200);
        sizeSpin->setValue(12);
        sizeSpin->setSuffix(QStringLiteral(" pt"));
        auto* bgChk = new QCheckBox(QStringLiteral("배경 흰색으로 덮기 (스캔본 위에 쓰기)"), &d);
        f->addRow(QStringLiteral("내용"), textEdit);
        f->addRow(QStringLiteral("글자 크기"), sizeSpin);
        f->addRow(bgChk);
        auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
        QObject::connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
        QObject::connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
        f->addRow(bb);
        if (d.exec() != QDialog::Accepted || textEdit->text().isEmpty()) return;
        QJsonObject op{
            {QStringLiteral("action"), QStringLiteral("text")},
            {QStringLiteral("page"), page},
            {QStringLiteral("x"), x},
            {QStringLiteral("y"), y},
            {QStringLiteral("text"), textEdit->text()},
            {QStringLiteral("size"), sizeSpin->value()},
        };
        if (bgChk->isChecked()) {
            op.insert(QStringLiteral("bg"), QJsonArray{1.0, 1.0, 1.0});
        }
        QJsonArray ops = prefix(cursor);
        ops.append(op);
        runEdit(ops, page, true);
    };

    auto* clickTextAct = bar->addAction(QStringLiteral("클릭 텍스트 수정"));
    auto* addTextModeAct = bar->addAction(QStringLiteral("클릭 텍스트 추가"));
    auto* dragCropAct = bar->addAction(QStringLiteral("드래그 자르기"));
    clickTextAct->setCheckable(true);
    addTextModeAct->setCheckable(true);
    dragCropAct->setCheckable(true);
    bar->addSeparator();

    auto syncModeUi = [&](Dx12Canvas::EditOverlayMode mode) {
        clickTextAct->setChecked(mode == Dx12Canvas::EditOverlayMode::ClickText);
        addTextModeAct->setChecked(mode == Dx12Canvas::EditOverlayMode::AddText);
        dragCropAct->setChecked(mode == Dx12Canvas::EditOverlayMode::DragCrop);
        if (mode == Dx12Canvas::EditOverlayMode::ClickText) {
            modeHint->setText(QStringLiteral("클릭 텍스트 수정 모드 · 페이지 위 글자를 바로 클릭하세요 (ESC로 해제)"));
            modeHint->setVisible(true);
        } else if (mode == Dx12Canvas::EditOverlayMode::AddText) {
            modeHint->setText(QStringLiteral("클릭 텍스트 추가 모드 · 글자를 넣을 위치를 클릭하세요 (ESC로 해제)"));
            modeHint->setVisible(true);
        } else if (mode == Dx12Canvas::EditOverlayMode::DragCrop) {
            modeHint->setText(QStringLiteral("드래그 자르기 모드 · 남길 영역을 마우스로 드래그하세요 (ESC로 해제)"));
            modeHint->setVisible(true);
        } else {
            modeHint->setVisible(false);
        }
    };
    QObject::connect(reader.canvas(), &Dx12Canvas::editOverlayModeChanged, &dialog, syncModeUi);
    QObject::connect(clickTextAct, &QAction::triggered, &dialog, [&](bool on) {
        reader.canvas()->setEditOverlayMode(
            on ? Dx12Canvas::EditOverlayMode::ClickText : Dx12Canvas::EditOverlayMode::None);
    });
    QObject::connect(addTextModeAct, &QAction::triggered, &dialog, [&](bool on) {
        reader.canvas()->setEditOverlayMode(
            on ? Dx12Canvas::EditOverlayMode::AddText : Dx12Canvas::EditOverlayMode::None);
    });
    QObject::connect(dragCropAct, &QAction::triggered, &dialog, [&](bool on) {
        reader.canvas()->setEditOverlayMode(
            on ? Dx12Canvas::EditOverlayMode::DragCrop : Dx12Canvas::EditOverlayMode::None);
    });
    QObject::connect(reader.canvas(), &Dx12Canvas::editClickTextRequested, &dialog,
                     [&](int page, const QPointF& pt) {
                         QJsonObject reply;
                         QString err;
                         if (!runEditorWorkerSync(&dialog, QJsonObject{
                                 {QStringLiteral("tool"), QStringLiteral("inspect_spans")},
                                 {QStringLiteral("source"), source},
                                 {QStringLiteral("operations"), prefix(cursor)},
                                 {QStringLiteral("page"), page},
                             }, &reply, &err)) {
                             return warn(err);
                         }
                         const QJsonArray spans = reply.value(QStringLiteral("spans")).toArray();
                         int bestIdx = -1;
                         double bestDist = std::numeric_limits<double>::max();
                         for (int i = 0; i < spans.size(); ++i) {
                             const auto b = spans.at(i).toObject().value(QStringLiteral("bbox")).toArray();
                             if (b.size() < 4) continue;
                             const QRectF r(QPointF(b[0].toDouble(), b[1].toDouble()),
                                            QPointF(b[2].toDouble(), b[3].toDouble()));
                             if (!r.adjusted(-4.0, -4.0, 4.0, 4.0).contains(pt)) continue;
                             const QPointF c = r.center();
                             const double d = QPointF(c - pt).manhattanLength();
                             if (d < bestDist) {
                                 bestDist = d;
                                 bestIdx = i;
                             }
                         }
                         if (bestIdx < 0) {
                             modeHint->setText(QStringLiteral("클릭한 위치에 편집할 텍스트가 없습니다. 글자 위를 클릭해 주세요 (ESC로 해제)"));
                             modeHint->setVisible(true);
                             return;
                         }
                         openReplaceDialog(page, bestIdx, spans.at(bestIdx).toObject());
                     });
    QObject::connect(reader.canvas(), &Dx12Canvas::editAddTextRequested, &dialog,
                     [&](int page, const QPointF& pt) {
                         openAddTextAtDialog(page, pt.x(), pt.y());
                     });
    QObject::connect(reader.canvas(), &Dx12Canvas::editCropRectSelected, &dialog,
                     [&](int page, const QRectF& norm) {
                         reader.canvas()->setEditOverlayMode(Dx12Canvas::EditOverlayMode::None);
                         openCropDialog(page,
                                        norm.left() * 100.0,
                                        norm.top() * 100.0,
                                        (1.0 - norm.right()) * 100.0,
                                        (1.0 - norm.bottom()) * 100.0);
                     });

    addBtn(QStringLiteral("여백 자르기..."), [&]() {
        openCropDialog(reader.canvas()->currentPage(), 5.0, 5.0, 5.0, 5.0);
    });

    addBtn(QStringLiteral("캔버스/도련..."), [&]() {
        QDialog d(&dialog);
        d.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
        d.setWindowTitle(QStringLiteral("캔버스 크기 및 도련 설정"));
        auto* f = new QFormLayout(&d);
        auto* preset = new QComboBox(&d);
        preset->addItem(QStringLiteral("A4 (210 × 297 mm)"), QSizeF(210, 297));
        preset->addItem(QStringLiteral("A3 (297 × 420 mm)"), QSizeF(297, 420));
        preset->addItem(QStringLiteral("B5 (176 × 250 mm)"), QSizeF(176, 250));
        preset->addItem(QStringLiteral("Letter (215.9 × 279.4 mm)"), QSizeF(215.9, 279.4));
        auto* wSpin = new QDoubleSpinBox(&d);
        auto* hSpin = new QDoubleSpinBox(&d);
        auto* bleedSpin = new QDoubleSpinBox(&d);
        wSpin->setRange(20, 2000); wSpin->setValue(210); wSpin->setSuffix(QStringLiteral(" mm"));
        hSpin->setRange(20, 2000); hSpin->setValue(297); hSpin->setSuffix(QStringLiteral(" mm"));
        bleedSpin->setRange(0, 50); bleedSpin->setValue(3.0); bleedSpin->setSuffix(QStringLiteral(" mm"));
        auto* applySize = new QCheckBox(QStringLiteral("캔버스 크기 변경"), &d);
        applySize->setChecked(true);
        auto* applyBleed = new QCheckBox(QStringLiteral("도련 여백 추가"), &d);
        auto* allChk = new QCheckBox(QStringLiteral("모든 페이지에 적용"), &d);
        QObject::connect(preset, QOverload<int>::of(&QComboBox::currentIndexChanged), &d, [&]() {
            const QSizeF mm = preset->currentData().toSizeF();
            wSpin->setValue(mm.width());
            hSpin->setValue(mm.height());
        });
        f->addRow(QStringLiteral("프리셋"), preset);
        f->addRow(applySize);
        f->addRow(QStringLiteral("너비"), wSpin);
        f->addRow(QStringLiteral("높이"), hSpin);
        f->addRow(applyBleed);
        f->addRow(QStringLiteral("사방 도련"), bleedSpin);
        f->addRow(allChk);
        auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
        QObject::connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
        QObject::connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
        f->addRow(bb);
        if (d.exec() != QDialog::Accepted) return;
        const int page = reader.canvas()->currentPage();
        const QJsonArray pages = targetPagesFor(page, reader.canvas()->pageCount(), allChk->isChecked());
        constexpr double kMmToPt = 72.0 / 25.4;
        QJsonArray ops = prefix(cursor);
        if (applySize->isChecked()) {
            ops.append(QJsonObject{
                {QStringLiteral("action"), QStringLiteral("canvas_size")},
                {QStringLiteral("pages"), pages},
                {QStringLiteral("width"), wSpin->value() * kMmToPt},
                {QStringLiteral("height"), hSpin->value() * kMmToPt},
            });
        }
        if (applyBleed->isChecked() && bleedSpin->value() > 0.0) {
            const double bPt = bleedSpin->value() * kMmToPt;
            ops.append(QJsonObject{
                {QStringLiteral("action"), QStringLiteral("bleed")},
                {QStringLiteral("pages"), pages},
                {QStringLiteral("left"), bPt},
                {QStringLiteral("top"), bPt},
                {QStringLiteral("right"), bPt},
                {QStringLiteral("bottom"), bPt},
            });
        }
        if (ops.size() != cursor) runEdit(ops, page, true);
    });

    addBtn(QStringLiteral("제본 안내선..."), [&]() {
        QDialog d(&dialog);
        d.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
        d.setWindowTitle(QStringLiteral("제본/접지 안내선 추가"));
        auto* f = new QFormLayout(&d);
        auto* edgeCombo = new QComboBox(&d);
        edgeCombo->addItem(QStringLiteral("왼쪽 기준"), QStringLiteral("left"));
        edgeCombo->addItem(QStringLiteral("오른쪽 기준"), QStringLiteral("right"));
        edgeCombo->addItem(QStringLiteral("위쪽 기준"), QStringLiteral("top"));
        edgeCombo->addItem(QStringLiteral("아래쪽 기준"), QStringLiteral("bottom"));
        edgeCombo->addItem(QStringLiteral("세로 중앙"), QStringLiteral("vertical-center"));
        edgeCombo->addItem(QStringLiteral("가로 중앙"), QStringLiteral("horizontal-center"));
        auto* offsetSpin = new QDoubleSpinBox(&d);
        offsetSpin->setRange(0.0, 200.0); offsetSpin->setValue(15.0); offsetSpin->setSuffix(QStringLiteral(" mm"));
        auto* insetSpin = new QDoubleSpinBox(&d);
        insetSpin->setRange(0.0, 100.0); insetSpin->setValue(5.0); insetSpin->setSuffix(QStringLiteral(" mm"));
        auto* dashedChk = new QCheckBox(QStringLiteral("점선으로 그리기"), &d); dashedChk->setChecked(true);
        auto* mirrorChk = new QCheckBox(QStringLiteral("홀/짝수 페이지 좌우 대칭"), &d);
        auto* allChk = new QCheckBox(QStringLiteral("모든 페이지에 적용"), &d); allChk->setChecked(true);
        f->addRow(QStringLiteral("위치"), edgeCombo);
        f->addRow(QStringLiteral("가장자리 거리"), offsetSpin);
        f->addRow(QStringLiteral("끝 여백"), insetSpin);
        f->addRow(dashedChk);
        f->addRow(mirrorChk);
        f->addRow(allChk);
        auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
        QObject::connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
        QObject::connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
        f->addRow(bb);
        if (d.exec() != QDialog::Accepted) return;
        constexpr double kMmToPt = 72.0 / 25.4;
        const int page = reader.canvas()->currentPage();
        QJsonArray ops = prefix(cursor);
        ops.append(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("binding_guides")},
            {QStringLiteral("pages"), targetPagesFor(page, reader.canvas()->pageCount(), allChk->isChecked())},
            {QStringLiteral("edge"), edgeCombo->currentData().toString()},
            {QStringLiteral("offset"), offsetSpin->value() * kMmToPt},
            {QStringLiteral("inset"), insetSpin->value() * kMmToPt},
            {QStringLiteral("dashed"), dashedChk->isChecked()},
            {QStringLiteral("mirror"), mirrorChk->isChecked()},
        });
        runEdit(ops, page, true);
    });

    addBtn(QStringLiteral("텍스트 수정"), [&]() {
        const int page = reader.canvas()->currentPage();
        QJsonObject reply;
        QString err;
        if (!runEditorWorkerSync(&dialog, QJsonObject{
                {QStringLiteral("tool"), QStringLiteral("inspect_spans")},
                {QStringLiteral("source"), source},
                {QStringLiteral("operations"), prefix(cursor)},
                {QStringLiteral("page"), page},
            }, &reply, &err)) {
            return warn(err);
        }
        const QJsonArray spans = reply.value(QStringLiteral("spans")).toArray();
        if (spans.isEmpty()) return warn(QStringLiteral("편집 가능한 텍스트가 없습니다."));
        QStringList labels;
        for (int i = 0; i < spans.size(); ++i) {
            const auto o = spans.at(i).toObject();
            labels << QStringLiteral("%1 · %2 (%3pt)")
                          .arg(i + 1)
                          .arg(o.value(QStringLiteral("text")).toString())
                          .arg(o.value(QStringLiteral("size")).toDouble(), 0, 'f', 1);
        }
        bool ok = false;
        const QString picked = QInputDialog::getItem(
            &dialog, QStringLiteral("텍스트 수정"), QStringLiteral("원문"), labels, 0, false, &ok);
        if (!ok) return;
        const int idx = labels.indexOf(picked);
        openReplaceDialog(page, idx, spans.at(idx).toObject());
    });

    addBtn(QStringLiteral("텍스트 추가"), [&]() {
        const int page = reader.canvas()->currentPage();
        bool ok = false;
        const QString text = QInputDialog::getText(
            &dialog, QStringLiteral("텍스트 추가"), QStringLiteral("내용"), QLineEdit::Normal, {}, &ok);
        if (!ok || text.isEmpty()) return;
        const int x = QInputDialog::getInt(&dialog, QStringLiteral("위치"), QStringLiteral("X (pt)"), 72, 0, 100000, 1, &ok);
        if (!ok) return;
        const int y = QInputDialog::getInt(&dialog, QStringLiteral("위치"), QStringLiteral("Y (pt)"), 72, 0, 100000, 1, &ok);
        if (!ok) return;
        const int size = QInputDialog::getInt(&dialog, QStringLiteral("글자 크기"), QStringLiteral("크기 (pt)"), 12, 4, 200, 1, &ok);
        if (!ok) return;
        QJsonArray ops = prefix(cursor);
        ops.append(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("text")},
            {QStringLiteral("page"), page},
            {QStringLiteral("x"), x},
            {QStringLiteral("y"), y},
            {QStringLiteral("text"), text},
            {QStringLiteral("size"), size},
        });
        runEdit(ops, page, true);
    });

    addBtn(QStringLiteral("워터마크..."), [&]() {
        QDialog d(&dialog);
        d.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
        d.setWindowTitle(QStringLiteral("워터마크 추가"));
        auto* f = new QFormLayout(&d);
        auto* textEdit = new QLineEdit(QStringLiteral("DRAFT"), &d);
        auto* sizeSpin = new QSpinBox(&d); sizeSpin->setRange(8, 200); sizeSpin->setValue(42);
        auto* opSpin = new QSpinBox(&d); opSpin->setRange(5, 100); opSpin->setValue(20); opSpin->setSuffix(QStringLiteral(" %"));
        auto* angleSpin = new QSpinBox(&d); angleSpin->setRange(-90, 90); angleSpin->setValue(-35); angleSpin->setSuffix(QStringLiteral("°"));
        auto* allChk = new QCheckBox(QStringLiteral("모든 페이지에 적용"), &d); allChk->setChecked(true);
        f->addRow(QStringLiteral("문구"), textEdit);
        f->addRow(QStringLiteral("글자 크기"), sizeSpin);
        f->addRow(QStringLiteral("투명도"), opSpin);
        f->addRow(QStringLiteral("각도"), angleSpin);
        f->addRow(allChk);
        auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
        QObject::connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
        QObject::connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
        f->addRow(bb);
        if (d.exec() != QDialog::Accepted || textEdit->text().trimmed().isEmpty()) return;
        const int page = reader.canvas()->currentPage();
        QJsonArray ops = prefix(cursor);
        ops.append(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("watermark_pages")},
            {QStringLiteral("pages"), targetPagesFor(page, reader.canvas()->pageCount(), allChk->isChecked())},
            {QStringLiteral("text"), textEdit->text().trimmed()},
            {QStringLiteral("fontsize"), sizeSpin->value()},
            {QStringLiteral("opacity"), opSpin->value() / 100.0},
            {QStringLiteral("angle"), angleSpin->value()},
        });
        runEdit(ops, page, true);
    });

    addBtn(QStringLiteral("문서 OCR..."), [&]() {
        showFullOcrDialog(&dialog, current, reader.canvas()->pageCount(), reader.canvas()->currentPage(),
                          [&](const QJsonArray& ocrOps) {
                              QJsonArray ops = prefix(cursor);
                              for (const auto& v : ocrOps) ops.append(v);
                              runEdit(ops, reader.canvas()->currentPage(), true);
                          });
    });

    auto* saveShortcut = new QShortcut(QKeySequence::Save, &dialog);
    QObject::connect(saveShortcut, &QShortcut::activated, &dialog, saveInPlace);

    // Check for crash-recovery draft from an interrupted editing session.
    if (QFile::exists(dialog.recoveryPath)) {
        QFile rf(dialog.recoveryPath);
        if (rf.open(QIODevice::ReadOnly)) {
            const QJsonObject rec = QJsonDocument::fromJson(rf.readAll()).object();
            const QJsonArray recOps = rec.value(QStringLiteral("operations")).toArray();
            if (!recOps.isEmpty()) {
                const auto ans = QMessageBox::question(
                    &dialog, QStringLiteral("편집본 복구"),
                    QStringLiteral("이 문서의 저장되지 않은 이전 편집 기록(%1건)을 복구할까요?").arg(recOps.size()));
                if (ans == QMessageBox::Yes) {
                    runEdit(recOps, 0, true);
                } else {
                    QFile::remove(dialog.recoveryPath);
                }
            }
        }
    }

    dialog.exec();
}
