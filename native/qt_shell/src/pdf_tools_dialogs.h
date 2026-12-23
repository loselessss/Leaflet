#pragma once

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QSet>
#include <QSpinBox>
#include <QVBoxLayout>
#include <functional>

inline bool resolveEditorWorkerCommand(QString& program, QStringList& args, QString& workDir) {
    const QString bundled = QCoreApplication::applicationDirPath() + QStringLiteral("/leaflet-editor.exe");
    if (QFile::exists(bundled)) {
        program = bundled;
        args.clear();
        workDir.clear();
        return true;
    }
    program = qEnvironmentVariable("LEAFLET_PYTHON_EXE", QStringLiteral("python"));
    workDir = qEnvironmentVariable("LEAFLET_REPO_ROOT");
    args = {QStringLiteral("-m"), QStringLiteral("pdfeditor.native_editor_worker")};
    return true;
}

inline bool resolveOcrWorkerCommand(QString& program, QStringList& args, QString& workDir) {
    const QString appDir = QCoreApplication::applicationDirPath();
    const QString localOcr = appDir + QStringLiteral("/ocr/leaflet-ocr.exe");
    if (QFile::exists(localOcr)) {
        program = localOcr;
        args.clear();
        workDir.clear();
        return true;
    }
    const QString siblingOcr = appDir + QStringLiteral("/../Leaflet-ocr/leaflet-ocr.exe");
    if (QFile::exists(siblingOcr)) {
        program = siblingOcr;
        args.clear();
        workDir.clear();
        return true;
    }
    program = qEnvironmentVariable("LEAFLET_PYTHON_EXE", QStringLiteral("python"));
    workDir = qEnvironmentVariable("LEAFLET_REPO_ROOT");
    args = {QStringLiteral("-m"), QStringLiteral("pdfeditor.ocr_subprocess")};
    return true;
}

inline bool runEditorWorkerSync(
    QWidget* parent,
    const QJsonObject& req,
    QJsonObject* replyOut = nullptr,
    QString* errorOut = nullptr,
    int timeoutMs = 120000) {
    Q_UNUSED(parent);
    QString program;
    QStringList args;
    QString workDir;
    resolveEditorWorkerCommand(program, args, workDir);
    QProcess proc;
    if (!workDir.isEmpty()) {
        proc.setWorkingDirectory(workDir);
    }
    QApplication::setOverrideCursor(Qt::BusyCursor);
    proc.start(program, args);
    if (!proc.waitForStarted(5000)) {
        QApplication::restoreOverrideCursor();
        if (errorOut) *errorOut = QStringLiteral("작업 프로세스를 시작할 수 없습니다.");
        return false;
    }
    proc.write(QJsonDocument(req).toJson(QJsonDocument::Compact));
    proc.closeWriteChannel();
    const bool finished = proc.waitForFinished(timeoutMs);
    QApplication::restoreOverrideCursor();
    if (!finished) {
        proc.kill();
        proc.waitForFinished(3000);
        if (errorOut) *errorOut = QStringLiteral("작업 시간이 초과되었습니다.");
        return false;
    }
    const QJsonObject reply = QJsonDocument::fromJson(proc.readAllStandardOutput()).object();
    if (replyOut) *replyOut = reply;
    if (proc.exitCode() != 0 || proc.exitStatus() != QProcess::NormalExit ||
        reply.isEmpty() || reply.contains(QStringLiteral("error"))) {
        if (errorOut) {
            *errorOut = reply.value(QStringLiteral("error")).toString(QStringLiteral("작업에 실패했습니다."));
        }
        return false;
    }
    return true;
}

inline QString showCompressPdfDialog(QWidget* parent, const QString& sourcePdfPath) {
    QString source = sourcePdfPath;
    if (source.isEmpty()) {
        source = QFileDialog::getOpenFileName(
            parent, QStringLiteral("압축할 PDF 선택"), QString(), QStringLiteral("PDF 파일 (*.pdf)"));
        if (source.isEmpty()) return {};
    }
    QDialog dialog(parent);
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    dialog.setWindowTitle(QStringLiteral("PDF 압축"));
    dialog.resize(400, 210);
    auto* layout = new QVBoxLayout(&dialog);
    const qint64 origSize = QFileInfo(source).size();
    layout->addWidget(new QLabel(
        QStringLiteral("원본: %1 (%2 KB)").arg(QFileInfo(source).fileName()).arg(origSize / 1024.0, 0, 'f', 1),
        &dialog));

    auto* presetCombo = new QComboBox(&dialog);
    presetCombo->addItem(QStringLiteral("무손실 최적화 (화질 유지)"), QStringLiteral("lossless"));
    presetCombo->addItem(QStringLiteral("균형 압축 (150 DPI, 권장)"), QStringLiteral("balanced"));
    presetCombo->addItem(QStringLiteral("강한 압축 (96 DPI, 최소 용량)"), QStringLiteral("strong"));
    presetCombo->setCurrentIndex(1);
    auto* form = new QFormLayout();
    form->addRow(QStringLiteral("압축 수준"), presetCombo);
    layout->addLayout(form);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("압축 저장..."));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("취소"));
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted) return {};

    const QFileInfo fi(source);
    const QString suggested = fi.dir().filePath(fi.completeBaseName() + QStringLiteral("_compressed.pdf"));
    QString dest = QFileDialog::getSaveFileName(
        parent, QStringLiteral("압축 PDF 저장"), suggested, QStringLiteral("PDF 파일 (*.pdf)"));
    if (dest.isEmpty()) return {};
    if (!dest.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive)) dest += QStringLiteral(".pdf");

    QJsonObject reply;
    QString err;
    const QJsonObject req{
        {QStringLiteral("tool"), QStringLiteral("compress")},
        {QStringLiteral("source"), source},
        {QStringLiteral("output"), dest},
        {QStringLiteral("preset"), presetCombo->currentData().toString()},
    };
    if (!runEditorWorkerSync(parent, req, &reply, &err)) {
        QMessageBox::warning(parent, QStringLiteral("PDF 압축"), err);
        return {};
    }
    const double beforeKb = reply.value(QStringLiteral("before_bytes")).toDouble(origSize) / 1024.0;
    const double afterKb = reply.value(QStringLiteral("after_bytes")).toDouble(0) / 1024.0;
    const double savedPct = (beforeKb > 0.0) ? (100.0 * (beforeKb - afterKb) / beforeKb) : 0.0;
    QMessageBox::information(
        parent, QStringLiteral("PDF 압축"),
        QStringLiteral("압축을 완료했습니다.\n%1 KB → %2 KB (%3% 절감)")
            .arg(beforeKb, 0, 'f', 1)
            .arg(afterKb, 0, 'f', 1)
            .arg(savedPct, 0, 'f', 1));
    return dest;
}

inline QString showMergePdfsDialog(QWidget* parent, const QString& initialPdfPath = QString()) {
    QDialog dialog(parent);
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    dialog.setWindowTitle(QStringLiteral("PDF 병합"));
    dialog.resize(480, 360);
    auto* layout = new QVBoxLayout(&dialog);
    layout->addWidget(new QLabel(QStringLiteral("순서대로 하나의 PDF로 합칩니다."), &dialog));

    auto* list = new QListWidget(&dialog);
    if (!initialPdfPath.isEmpty()) {
        list->addItem(initialPdfPath);
    }
    layout->addWidget(list, 1);

    auto* row = new QHBoxLayout();
    auto* addBtn = new QPushButton(QStringLiteral("추가..."), &dialog);
    auto* upBtn = new QPushButton(QStringLiteral("위로"), &dialog);
    auto* downBtn = new QPushButton(QStringLiteral("아래로"), &dialog);
    auto* remBtn = new QPushButton(QStringLiteral("제거"), &dialog);
    row->addWidget(addBtn);
    row->addWidget(upBtn);
    row->addWidget(downBtn);
    row->addWidget(remBtn);
    row->addStretch(1);
    layout->addLayout(row);

    QObject::connect(addBtn, &QPushButton::clicked, &dialog, [&]() {
        const QStringList files = QFileDialog::getOpenFileNames(
            &dialog, QStringLiteral("PDF 파일 추가"), QString(), QStringLiteral("PDF 파일 (*.pdf)"));
        for (const QString& f : files) list->addItem(f);
    });
    QObject::connect(upBtn, &QPushButton::clicked, &dialog, [&]() {
        const int r = list->currentRow();
        if (r > 0) {
            QListWidgetItem* it = list->takeItem(r);
            list->insertItem(r - 1, it);
            list->setCurrentRow(r - 1);
        }
    });
    QObject::connect(downBtn, &QPushButton::clicked, &dialog, [&]() {
        const int r = list->currentRow();
        if (r >= 0 && r + 1 < list->count()) {
            QListWidgetItem* it = list->takeItem(r);
            list->insertItem(r + 1, it);
            list->setCurrentRow(r + 1);
        }
    });
    QObject::connect(remBtn, &QPushButton::clicked, &dialog, [&]() {
        const int r = list->currentRow();
        if (r >= 0) delete list->takeItem(r);
    });

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("병합 저장..."));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("취소"));
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&]() {
        if (list->count() < 2) {
            QMessageBox::information(&dialog, QStringLiteral("PDF 병합"), QStringLiteral("PDF 파일을 2개 이상 추가하세요."));
            return;
        }
        dialog.accept();
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted) return {};

    QString dest = QFileDialog::getSaveFileName(
        parent, QStringLiteral("병합 PDF 저장"), QString(), QStringLiteral("PDF 파일 (*.pdf)"));
    if (dest.isEmpty()) return {};
    if (!dest.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive)) dest += QStringLiteral(".pdf");

    QJsonArray files;
    for (int i = 0; i < list->count(); ++i) files.append(list->item(i)->text());
    QJsonObject reply;
    QString err;
    if (!runEditorWorkerSync(parent, QJsonObject{
            {QStringLiteral("tool"), QStringLiteral("merge")},
            {QStringLiteral("files"), files},
            {QStringLiteral("output"), dest},
        }, &reply, &err)) {
        QMessageBox::warning(parent, QStringLiteral("PDF 병합"), err);
        return {};
    }
    QMessageBox::information(
        parent, QStringLiteral("PDF 병합"),
        QStringLiteral("총 %1쪽을 병합했습니다.").arg(reply.value(QStringLiteral("pages")).toInt()));
    return dest;
}

inline bool showSplitPdfDialog(QWidget* parent, const QString& sourcePdfPath, int pageCount) {
    QString source = sourcePdfPath;
    if (source.isEmpty()) {
        source = QFileDialog::getOpenFileName(
            parent, QStringLiteral("분할할 PDF 선택"), QString(), QStringLiteral("PDF 파일 (*.pdf)"));
        if (source.isEmpty()) return false;
    }
    QDialog dialog(parent);
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    dialog.setWindowTitle(QStringLiteral("PDF 분할"));
    dialog.resize(440, 200);
    auto* layout = new QVBoxLayout(&dialog);
    const QString hint = pageCount > 0
                             ? QStringLiteral("예: 1-3;4,6;7-%1  (모두 1쪽씩 분리: *)").arg(pageCount)
                             : QStringLiteral("예: 1-3;4,6;7-9  (모두 1쪽씩 분리: *)");
    layout->addWidget(new QLabel(hint, &dialog));
    auto* rangeEdit = new QLineEdit(QStringLiteral("*"), &dialog);
    auto* form = new QFormLayout();
    form->addRow(QStringLiteral("분리 범위"), rangeEdit);
    layout->addLayout(form);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("폴더 선택 후 분할"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("취소"));
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted) return false;

    const QString outDir = QFileDialog::getExistingDirectory(parent, QStringLiteral("분할 파일 저장 폴더"));
    if (outDir.isEmpty()) return false;

    QJsonObject reply;
    QString err;
    if (!runEditorWorkerSync(parent, QJsonObject{
            {QStringLiteral("tool"), QStringLiteral("split")},
            {QStringLiteral("source"), source},
            {QStringLiteral("ranges"), rangeEdit->text().trimmed()},
            {QStringLiteral("output_dir"), outDir},
        }, &reply, &err)) {
        QMessageBox::warning(parent, QStringLiteral("PDF 분할"), err);
        return false;
    }
    const int n = reply.value(QStringLiteral("files")).toArray().size();
    QMessageBox::information(
        parent, QStringLiteral("PDF 분할"),
        QStringLiteral("PDF %1개로 분할했습니다.").arg(n));
    return true;
}

inline bool showPdfToImagesDialog(
    QWidget* parent, const QString& sourcePdfPath, int pageCount, int currentPage) {
    QString source = sourcePdfPath;
    if (source.isEmpty()) {
        source = QFileDialog::getOpenFileName(
            parent, QStringLiteral("변환할 PDF 선택"), QString(), QStringLiteral("PDF 파일 (*.pdf)"));
        if (source.isEmpty()) return false;
    }
    QDialog dialog(parent);
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    dialog.setWindowTitle(QStringLiteral("PDF → 이미지"));
    dialog.resize(400, 220);
    auto* layout = new QVBoxLayout(&dialog);
    auto* form = new QFormLayout();
    auto* fmtCombo = new QComboBox(&dialog);
    fmtCombo->addItem(QStringLiteral("PNG (무손실)"), QStringLiteral("png"));
    fmtCombo->addItem(QStringLiteral("JPEG (작은 용량)"), QStringLiteral("jpeg"));
    auto* dpiCombo = new QComboBox(&dialog);
    dpiCombo->addItem(QStringLiteral("150 DPI"), 150);
    dpiCombo->addItem(QStringLiteral("200 DPI (권장)"), 200);
    dpiCombo->addItem(QStringLiteral("300 DPI (고화질)"), 300);
    dpiCombo->setCurrentIndex(1);
    auto* scopeCombo = new QComboBox(&dialog);
    scopeCombo->addItem(QStringLiteral("전체 페이지"), QStringLiteral("all"));
    if (pageCount > 0) {
        scopeCombo->addItem(QStringLiteral("현재 페이지 (p.%1)").arg(currentPage + 1), QStringLiteral("current"));
    }
    form->addRow(QStringLiteral("이미지 형식"), fmtCombo);
    form->addRow(QStringLiteral("해상도"), dpiCombo);
    form->addRow(QStringLiteral("대상 범위"), scopeCombo);
    layout->addLayout(form);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("폴더 선택 후 저장"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("취소"));
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted) return false;

    const QString outDir = QFileDialog::getExistingDirectory(parent, QStringLiteral("이미지 저장 폴더"));
    if (outDir.isEmpty()) return false;

    QJsonObject req{
        {QStringLiteral("tool"), QStringLiteral("pdf_to_images")},
        {QStringLiteral("source"), source},
        {QStringLiteral("output_dir"), outDir},
        {QStringLiteral("format"), fmtCombo->currentData().toString()},
        {QStringLiteral("dpi"), dpiCombo->currentData().toInt()},
    };
    if (scopeCombo->currentData().toString() == QStringLiteral("current")) {
        req.insert(QStringLiteral("pages"), QJsonArray{currentPage});
    }
    QJsonObject reply;
    QString err;
    if (!runEditorWorkerSync(parent, req, &reply, &err)) {
        QMessageBox::warning(parent, QStringLiteral("PDF → 이미지"), err);
        return false;
    }
    const int n = reply.value(QStringLiteral("files")).toArray().size();
    QMessageBox::information(
        parent, QStringLiteral("PDF → 이미지"),
        QStringLiteral("이미지 %1장을 저장했습니다.").arg(n));
    return true;
}

inline QString showImagesToPdfDialog(QWidget* parent) {
    const QStringList images = QFileDialog::getOpenFileNames(
        parent, QStringLiteral("PDF로 만들 이미지 선택"), QString(),
        QStringLiteral("이미지 파일 (*.png *.jpg *.jpeg *.bmp *.tif *.tiff);;모든 파일 (*)"));
    if (images.isEmpty()) return {};
    QString dest = QFileDialog::getSaveFileName(
        parent, QStringLiteral("PDF 저장"), QString(), QStringLiteral("PDF 파일 (*.pdf)"));
    if (dest.isEmpty()) return {};
    if (!dest.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive)) dest += QStringLiteral(".pdf");

    QJsonArray arr;
    for (const QString& p : images) arr.append(p);
    QJsonObject reply;
    QString err;
    if (!runEditorWorkerSync(parent, QJsonObject{
            {QStringLiteral("tool"), QStringLiteral("images_to_pdf")},
            {QStringLiteral("files"), arr},
            {QStringLiteral("output"), dest},
        }, &reply, &err)) {
        QMessageBox::warning(parent, QStringLiteral("이미지 → PDF"), err);
        return {};
    }
    QMessageBox::information(
        parent, QStringLiteral("이미지 → PDF"),
        QStringLiteral("이미지 %1장을 PDF로 변환했습니다.").arg(reply.value(QStringLiteral("pages")).toInt()));
    return dest;
}

inline QString showSaveOptionsDialog(
    QWidget* parent,
    const QString& sourcePdfPath,
    const QJsonArray& ops = QJsonArray()) {
    QDialog dialog(parent);
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    dialog.setWindowTitle(QStringLiteral("옵션 저장 / 이미지 PDF"));
    dialog.resize(440, 260);
    auto* layout = new QVBoxLayout(&dialog);

    auto* rmMeta = new QCheckBox(QStringLiteral("문서 메타데이터 제거 (작성자·제목·날짜 등)"), &dialog);
    auto* rmEdit = new QCheckBox(QStringLiteral("편집 데이터 정리 (보조 편집 정보 제거)"), &dialog);
    auto* rmAi = new QCheckBox(QStringLiteral("Illustrator 편집 사본 분리 (수정한 PDF 내용 기준)"), &dialog);
    auto* rasterCheck = new QCheckBox(QStringLiteral("이미지 PDF로 저장 (텍스트·객체 수정 불가)"), &dialog);
    auto* dpiCombo = new QComboBox(&dialog);
    dpiCombo->addItem(QStringLiteral("150 DPI"), 150);
    dpiCombo->addItem(QStringLiteral("200 DPI (권장)"), 200);
    dpiCombo->addItem(QStringLiteral("300 DPI (고화질)"), 300);
    dpiCombo->setCurrentIndex(1);
    dpiCombo->setEnabled(false);
    QObject::connect(rasterCheck, &QCheckBox::toggled, dpiCombo, &QComboBox::setEnabled);

    layout->addWidget(rmMeta);
    layout->addWidget(rmEdit);
    layout->addWidget(rmAi);
    layout->addSpacing(6);
    layout->addWidget(rasterCheck);
    auto* dpiRow = new QFormLayout();
    dpiRow->addRow(QStringLiteral("이미지 해상도"), dpiCombo);
    layout->addLayout(dpiRow);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("다른 이름으로 저장..."));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("취소"));
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted) return {};

    const QFileInfo fi(sourcePdfPath);
    const QString suffix = rasterCheck->isChecked() ? QStringLiteral("_image.pdf") : QStringLiteral("_clean.pdf");
    QString dest = QFileDialog::getSaveFileName(
        parent, QStringLiteral("옵션 저장"), fi.dir().filePath(fi.completeBaseName() + suffix),
        QStringLiteral("PDF 파일 (*.pdf)"));
    if (dest.isEmpty()) return {};
    if (!dest.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive)) dest += QStringLiteral(".pdf");

    QJsonObject req{
        {QStringLiteral("source"), sourcePdfPath},
        {QStringLiteral("output"), dest},
        {QStringLiteral("operations"), ops},
        {QStringLiteral("remove_metadata"), rmMeta->isChecked()},
        {QStringLiteral("remove_editing_data"), rmEdit->isChecked()},
    };
    if (rmAi->isChecked()) {
        req.insert(QStringLiteral("illustrator_compatible"), false);
    }
    if (rasterCheck->isChecked()) {
        req.insert(QStringLiteral("rasterize_dpi"), dpiCombo->currentData().toInt());
    }
    QJsonObject reply;
    QString err;
    if (!runEditorWorkerSync(parent, req, &reply, &err, 180000)) {
        QMessageBox::warning(parent, QStringLiteral("옵션 저장"), err);
        return {};
    }
    QMessageBox::information(parent, QStringLiteral("옵션 저장"), QStringLiteral("저장을 완료했습니다."));
    return dest;
}

inline QVector<int> parseSimplePageSelection(const QString& text, int pageCount) {
    QVector<int> pages;
    QSet<int> seen;
    const QStringList parts = text.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString& raw : parts) {
        const QString t = raw.trimmed();
        const QRegularExpression re(QStringLiteral(R"(^(\d+)(?:\s*-\s*(\d+))?$)"));
        const auto m = re.match(t);
        if (!m.hasMatch()) return {};
        const int a = m.captured(1).toInt();
        const int b = m.captured(2).isEmpty() ? a : m.captured(2).toInt();
        if (a < 1 || b < a || b > pageCount) return {};
        for (int p = a - 1; p <= b - 1; ++p) {
            if (!seen.contains(p)) {
                seen.insert(p);
                pages.append(p);
            }
        }
    }
    std::sort(pages.begin(), pages.end());
    return pages;
}

inline bool showFullOcrDialog(
    QWidget* parent,
    const QString& pdfPath,
    int pageCount,
    int currentPage,
    const std::function<void(const QJsonArray& ocrOps)>& onApplyOcrOps = nullptr) {
    if (pdfPath.isEmpty() || pageCount <= 0) return false;
    QDialog dialog(parent);
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    dialog.setWindowTitle(QStringLiteral("문서 OCR"));
    dialog.resize(480, 290);
    auto* layout = new QVBoxLayout(&dialog);

    auto* curRadio = new QRadioButton(QStringLiteral("현재 페이지 (p.%1)").arg(currentPage + 1), &dialog);
    auto* allRadio = new QRadioButton(QStringLiteral("전체 페이지 (1-%1)").arg(pageCount), &dialog);
    auto* rangeRadio = new QRadioButton(QStringLiteral("페이지 범위 지정"), &dialog);
    auto* rangeEdit = new QLineEdit(QStringLiteral("1-%1").arg(pageCount), &dialog);
    rangeEdit->setEnabled(false);
    QObject::connect(rangeRadio, &QRadioButton::toggled, rangeEdit, &QLineEdit::setEnabled);
    allRadio->setChecked(true);

    layout->addWidget(curRadio);
    layout->addWidget(allRadio);
    auto* rangeRow = new QHBoxLayout();
    rangeRow->addWidget(rangeRadio);
    rangeRow->addWidget(rangeEdit, 1);
    layout->addLayout(rangeRow);

    auto* engineCombo = new QComboBox(&dialog);
    engineCombo->addItem(QStringLiteral("RapidOCR (오프라인 기본)"), QStringLiteral("rapidocr"));
    engineCombo->addItem(QStringLiteral("PaddleOCR-VL (선택 엔진)"), QStringLiteral("vl"));
    auto* form = new QFormLayout();
    form->addRow(QStringLiteral("OCR 엔진"), engineCombo);
    layout->addLayout(form);

    auto* progressBar = new QProgressBar(&dialog);
    progressBar->setRange(0, 100);
    progressBar->setValue(0);
    progressBar->setVisible(false);
    auto* statusLabel = new QLabel(QString(), &dialog);
    layout->addWidget(progressBar);
    layout->addWidget(statusLabel);

    auto* btnRow = new QHBoxLayout();
    auto* startBtn = new QPushButton(QStringLiteral("OCR 시작"), &dialog);
    auto* cancelBtn = new QPushButton(QStringLiteral("취소"), &dialog);
    btnRow->addStretch(1);
    btnRow->addWidget(startBtn);
    btnRow->addWidget(cancelBtn);
    layout->addLayout(btnRow);

    QProcess* proc = nullptr;
    bool cancelled = false;
    bool succeeded = false;
    QJsonArray ocrOps;

    QObject::connect(cancelBtn, &QPushButton::clicked, &dialog, [&]() {
        cancelled = true;
        if (proc && proc->state() != QProcess::NotRunning) {
            proc->kill();
            proc->waitForFinished(2000);
        }
        dialog.reject();
    });

    QObject::connect(startBtn, &QPushButton::clicked, &dialog, [&]() {
        QVector<int> pages;
        if (curRadio->isChecked()) {
            pages = {currentPage};
        } else if (allRadio->isChecked()) {
            for (int i = 0; i < pageCount; ++i) pages.append(i);
        } else {
            pages = parseSimplePageSelection(rangeEdit->text(), pageCount);
            if (pages.isEmpty()) {
                QMessageBox::warning(&dialog, QStringLiteral("문서 OCR"), QStringLiteral("올바른 페이지 범위를 입력하세요."));
                return;
            }
        }

        startBtn->setEnabled(false);
        curRadio->setEnabled(false);
        allRadio->setEnabled(false);
        rangeRadio->setEnabled(false);
        rangeEdit->setEnabled(false);
        engineCombo->setEnabled(false);
        progressBar->setVisible(true);
        progressBar->setRange(0, pages.size());
        progressBar->setValue(0);
        statusLabel->setText(QStringLiteral("OCR 준비 중..."));

        QString program, workDir;
        QStringList args;
        resolveOcrWorkerCommand(program, args, workDir);
        proc = new QProcess(&dialog);
        if (!workDir.isEmpty()) proc->setWorkingDirectory(workDir);

        auto* lineBuf = new QByteArray();
        QObject::connect(proc, &QProcess::readyReadStandardOutput, &dialog, [&, lineBuf, pages]() {
            lineBuf->append(proc->readAllStandardOutput());
            int nl = -1;
            while ((nl = lineBuf->indexOf('\n')) >= 0) {
                const QByteArray line = lineBuf->left(nl).trimmed();
                lineBuf->remove(0, nl + 1);
                if (!line.startsWith('{')) continue;
                const QJsonObject obj = QJsonDocument::fromJson(line).object();
                const QString type = obj.value(QStringLiteral("type")).toString();
                if (type == QStringLiteral("page")) {
                    const int p = obj.value(QStringLiteral("page")).toInt(pages.first());
                    const QJsonArray items = obj.value(QStringLiteral("items")).toArray();
                    if (!items.isEmpty()) {
                        ocrOps.append(QJsonObject{
                            {QStringLiteral("action"), QStringLiteral("ocr")},
                            {QStringLiteral("page"), p},
                            {QStringLiteral("items"), items},
                        });
                    }
                    const int done = progressBar->value() + 1;
                    progressBar->setValue(qMin(done, progressBar->maximum()));
                    statusLabel->setText(QStringLiteral("%1 / %2 페이지 인식 완료").arg(done).arg(pages.size()));
                } else if (type == QStringLiteral("error")) {
                    statusLabel->setText(obj.value(QStringLiteral("message")).toString());
                }
            }
        });

        QObject::connect(proc, &QProcess::errorOccurred, &dialog, [&, lineBuf](QProcess::ProcessError e) {
            if (e != QProcess::FailedToStart) return;
            delete lineBuf;
            proc->deleteLater();
            proc = nullptr;
            QMessageBox::warning(&dialog, QStringLiteral("문서 OCR"), QStringLiteral("OCR 워커를 시작할 수 없습니다."));
            dialog.reject();
        });

        QObject::connect(proc, &QProcess::finished, &dialog, [&, lineBuf](int code, QProcess::ExitStatus st) {
            delete lineBuf;
            proc->deleteLater();
            proc = nullptr;
            if (cancelled) return;
            if (code != 0 || st != QProcess::NormalExit) {
                QMessageBox::warning(&dialog, QStringLiteral("문서 OCR"),
                                     statusLabel->text().isEmpty() ? QStringLiteral("OCR 작업에 실패했습니다.") : statusLabel->text());
                dialog.reject();
                return;
            }
            if (ocrOps.isEmpty()) {
                QMessageBox::information(&dialog, QStringLiteral("문서 OCR"), QStringLiteral("인식된 텍스트가 없습니다."));
                dialog.reject();
                return;
            }
            if (onApplyOcrOps) {
                onApplyOcrOps(ocrOps);
                succeeded = true;
                dialog.accept();
                return;
            }
            QJsonObject reply;
            QString err;
            const QJsonObject req{
                {QStringLiteral("source"), pdfPath},
                {QStringLiteral("in_place"), true},
                {QStringLiteral("operations"), ocrOps},
            };
            if (!runEditorWorkerSync(&dialog, req, &reply, &err)) {
                QMessageBox::warning(&dialog, QStringLiteral("문서 OCR"), err);
                dialog.reject();
                return;
            }
            succeeded = true;
            QMessageBox::information(
                &dialog, QStringLiteral("문서 OCR"),
                QStringLiteral("%1페이지에 검색 가능한 텍스트를 저장했습니다.").arg(ocrOps.size()));
            dialog.accept();
        });

        QJsonArray jsonPages;
        for (int p : pages) jsonPages.append(p);
        const QJsonObject job{
            {QStringLiteral("path"), pdfPath},
            {QStringLiteral("pages"), jsonPages},
            {QStringLiteral("engine"), engineCombo->currentData().toString()},
        };
        proc->start(program, args);
        proc->write(QJsonDocument(job).toJson(QJsonDocument::Compact) + '\n');
        proc->closeWriteChannel();
    });

    dialog.exec();
    return succeeded;
}
