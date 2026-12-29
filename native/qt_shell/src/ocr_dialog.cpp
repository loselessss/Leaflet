#include "ocr_dialog.h"
#include "i18n.h"

#include "fluent_icons.h"
#include "fluent_theme.h"
#include "pdf_bridge.h"
#include "pdf_tools_dialogs.h"
#include "window_chrome.h"

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMetaObject>
#include <QPainter>
#include <QPalette>
#include <QPointer>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QRunnable>
#include <QSet>
#include <QSlider>
#include <QStyle>
#include <QThreadPool>
#include <QToolButton>
#include <QVBoxLayout>
#include <QVector>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>

namespace {

constexpr int kMaxPreviewCache = 16;

struct PageAdjustment {
    int brightness = 0;
    int contrast = 0;
    bool isNeutral() const noexcept { return brightness == 0 && contrast == 0; }
};

QImage applyPreviewLut(const QImage& src, int brightness, int contrast) {
    brightness = std::clamp(brightness, -100, 100);
    contrast = std::clamp(contrast, -100, 100);
    if (src.isNull() || (brightness == 0 && contrast == 0)) {
        return src;
    }

    QImage img = (src.format() == QImage::Format_ARGB32 ||
                  src.format() == QImage::Format_RGB32 ||
                  src.format() == QImage::Format_ARGB32_Premultiplied)
                     ? src.copy()
                     : src.convertToFormat(QImage::Format_ARGB32);

    const double factor = (contrast >= 0)
                              ? (1.0 + (contrast / 100.0) * 1.5)
                              : std::max(0.15, 1.0 + (contrast / 100.0) * 0.85);
    const double offset = brightness * 1.28;
    std::array<uint8_t, 256> lut{};
    for (int v = 0; v < 256; ++v) {
        const long mapped = std::lround((static_cast<double>(v) - 128.0) * factor + 128.0 + offset);
        lut[static_cast<size_t>(v)] = static_cast<uint8_t>(std::clamp(mapped, 0L, 255L));
    }

    const int h = img.height();
    const int w = img.width();
    for (int y = 0; y < h; ++y) {
        uint8_t* row = img.scanLine(y);
        for (int x = 0; x < w; ++x) {
            uint8_t* px = row + x * 4; // BGRA on little-endian Windows
            px[0] = lut[px[0]];
            px[1] = lut[px[1]];
            px[2] = lut[px[2]];
        }
    }
    return img;
}

class OcrPreviewCanvas final : public QWidget {
public:
    explicit OcrPreviewCanvas(bool darkTheme, QWidget* parent = nullptr)
        : QWidget(parent), darkTheme_(darkTheme) {
        setMinimumSize(320, 360);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }

    void setPreviewImage(const QImage& image) {
        image_ = image;
        loading_ = false;
        errorText_.clear();
        update();
    }

    void setLoading() {
        loading_ = true;
        errorText_.clear();
        update();
    }

    void setError(const QString& text) {
        loading_ = false;
        errorText_ = text;
        image_ = QImage();
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);

        const QColor bg = darkTheme_ ? QColor(0x1f, 0x1f, 0x1f) : QColor(0xeb, 0xee, 0xf2);
        const QColor frameBorder = darkTheme_ ? QColor(0x38, 0x38, 0x38) : QColor(0xd8, 0xdc, 0xe2);
        p.fillRect(rect(), bg);
        p.setPen(QPen(frameBorder, 1.0));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(rect().adjusted(0, 0, -1, -1), 8, 8);

        if (loading_) {
            p.setPen(darkTheme_ ? QColor(0xb0, 0xb0, 0xb0) : QColor(0x61, 0x61, 0x61));
            p.drawText(rect(), Qt::AlignCenter, trKo("미리보기 렌더링 중..."));
            return;
        }
        if (!errorText_.isEmpty()) {
            p.setPen(darkTheme_ ? QColor(0xd9, 0x77, 0x77) : QColor(0xb9, 0x1c, 0x1c));
            p.drawText(rect().adjusted(16, 16, -16, -16), Qt::AlignCenter | Qt::TextWordWrap, errorText_);
            return;
        }
        if (image_.isNull()) {
            p.setPen(darkTheme_ ? QColor(0x9a, 0x9a, 0x9a) : QColor(0x70, 0x70, 0x70));
            p.drawText(rect(), Qt::AlignCenter, trKo("미리보기할 페이지가 없습니다."));
            return;
        }

        const QRect avail = rect().adjusted(20, 20, -20, -20);
        if (avail.width() <= 4 || avail.height() <= 4) return;
        const QSize fitted = image_.size().scaled(avail.size(), Qt::KeepAspectRatio);
        const QRect target(
            avail.left() + (avail.width() - fitted.width()) / 2,
            avail.top() + (avail.height() - fitted.height()) / 2,
            fitted.width(),
            fitted.height());

        // Subtle paper shadow & crisp border
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0, 0, 0, darkTheme_ ? 72 : 28));
        p.drawRoundedRect(target.adjusted(2, 3, 2, 3), 2, 2);

        p.fillRect(target, Qt::white);
        p.drawImage(target, image_);
        p.setPen(QPen(darkTheme_ ? QColor(0x4a, 0x4a, 0x4a) : QColor(0xc8, 0xcc, 0xd2), 1.0));
        p.setBrush(Qt::NoBrush);
        p.drawRect(target);
    }

private:
    bool darkTheme_ = false;
    bool loading_ = false;
    QImage image_;
    QString errorText_;
};

class OcrPreviewTask final : public QRunnable {
public:
    OcrPreviewTask(
        QString pdfPath,
        int pageIndex,
        int gen,
        std::function<void(int page, int gen, QImage img)> callback)
        : pdfPath_(std::move(pdfPath))
        , pageIndex_(pageIndex)
        , gen_(gen)
        , callback_(std::move(callback)) {
        setAutoDelete(true);
    }

    void run() override {
        QImage img = PdfBridge::instance().renderBgra(pdfPath_, pageIndex_, 1.5f, 1100);
        if (callback_) {
            callback_(pageIndex_, gen_, std::move(img));
        }
    }

private:
    QString pdfPath_;
    int pageIndex_ = 0;
    int gen_ = 0;
    std::function<void(int page, int gen, QImage img)> callback_;
};

QString signedText(int v) {
    return (v > 0) ? QStringLiteral("+%1").arg(v) : QString::number(v);
}

QPushButton* makeCardButton(const QString& text, QWidget* parent) {
    auto* btn = new QPushButton(text, parent);
    btn->setCursor(Qt::PointingHandCursor);
    return btn;
}

} // namespace

bool showFullOcrDialog(
    QWidget* parent,
    const QString& pdfPath,
    int pageCount,
    int currentPage,
    const std::function<void(const QJsonArray& ocrOps)>& onApplyOcrOps,
    const QString& displayFileName) {
    if (pdfPath.isEmpty() || pageCount <= 0) return false;
    if (!onApplyOcrOps) {
        QJsonObject infoReply;
        QString infoErr;
        if (runEditorWorkerSync(parent, QJsonObject{
                {QStringLiteral("tool"), QStringLiteral("inspect_pdfa")},
                {QStringLiteral("source"), pdfPath},
            }, &infoReply, &infoErr)) {
            const QString restriction = infoReply.value(QStringLiteral("edit_restriction")).toString();
            if (!restriction.isEmpty()) {
                QMessageBox::warning(parent, trKo("문서 OCR"), restriction);
                return false;
            }
        }
    }

    const bool darkTheme = qApp && qApp->palette().color(QPalette::Window).lightness() < 128;
    const QString docFileName = displayFileName.isEmpty() ? QFileInfo(pdfPath).fileName() : displayFileName;
    int previewPage = std::clamp(currentPage, 0, pageCount - 1);

    QDialog dialog(parent);
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    dialog.setWindowFlag(Qt::WindowMaximizeButtonHint, true);
    dialog.setWindowTitle(trKo("문서 OCR · ") + docFileName);
    dialog.resize(980, 680);
    dialog.setMinimumSize(820, 560);
    applyWindows11RoundedCorners(&dialog);
    applyWindowDarkTitleBar(&dialog, darkTheme);

    auto* root = new QVBoxLayout(&dialog);
    root->setContentsMargins(14, 14, 14, 12);
    root->setSpacing(10);

    // Main 3-pane workspace
    auto* body = new QHBoxLayout();
    body->setSpacing(12);
    root->addLayout(body, 1);

    // --- Left Pane: Page Selection ---
    auto* leftPane = new QWidget(&dialog);
    leftPane->setFixedWidth(196);
    auto* leftLay = new QVBoxLayout(leftPane);
    leftLay->setContentsMargins(0, 0, 0, 0);
    leftLay->setSpacing(8);

    auto* leftTitle = new QLabel(trKo("인식할 페이지"), leftPane);
    leftTitle->setProperty("role", QStringLiteral("cardTitle"));
    leftLay->addWidget(leftTitle);

    auto* quickRow = new QHBoxLayout();
    quickRow->setSpacing(4);
    auto* selAllBtn = makeCardButton(trKo("전체"), leftPane);
    auto* selCurBtn = makeCardButton(trKo("현재"), leftPane);
    auto* selNoneBtn = makeCardButton(trKo("해제"), leftPane);
    quickRow->addWidget(selAllBtn);
    quickRow->addWidget(selCurBtn);
    quickRow->addWidget(selNoneBtn);
    leftLay->addLayout(quickRow);

    auto* rangeRow = new QHBoxLayout();
    rangeRow->setSpacing(4);
    auto* rangeEdit = new QLineEdit(QStringLiteral("1-%1").arg(pageCount), leftPane);
    rangeEdit->setPlaceholderText(trKo("예: 1-3, 5"));
    auto* applyRangeBtn = makeCardButton(trKo("적용"), leftPane);
    rangeRow->addWidget(rangeEdit, 1);
    rangeRow->addWidget(applyRangeBtn);
    leftLay->addLayout(rangeRow);

    auto* pageList = new QListWidget(leftPane);
    pageList->setUniformItemSizes(true);
    for (int i = 0; i < pageCount; ++i) {
        auto* item = new QListWidgetItem(QStringLiteral("p.%1").arg(i + 1), pageList);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Checked);
    }
    pageList->setCurrentRow(previewPage);
    leftLay->addWidget(pageList, 1);
    body->addWidget(leftPane);

    // --- Center Pane: CPU Preview ---
    auto* centerPane = new QWidget(&dialog);
    auto* centerLay = new QVBoxLayout(centerPane);
    centerLay->setContentsMargins(0, 0, 0, 0);
    centerLay->setSpacing(8);

    auto* navRow = new QHBoxLayout();
    navRow->setSpacing(6);
    auto* prevBtn = new QToolButton(centerPane);
    prevBtn->setText(QStringLiteral("◀"));
    prevBtn->setToolButtonStyle(Qt::ToolButtonTextOnly);
    prevBtn->setToolTip(trKo("이전 페이지"));
    prevBtn->setCursor(Qt::PointingHandCursor);
    prevBtn->setFixedSize(30, 28);
    auto* pageBadge = new QLabel(centerPane);
    pageBadge->setAlignment(Qt::AlignCenter);
    pageBadge->setMinimumWidth(88);
    auto* nextBtn = new QToolButton(centerPane);
    nextBtn->setText(QStringLiteral("▶"));
    nextBtn->setToolButtonStyle(Qt::ToolButtonTextOnly);
    nextBtn->setToolTip(trKo("다음 페이지"));
    nextBtn->setCursor(Qt::PointingHandCursor);
    nextBtn->setFixedSize(30, 28);

    auto* compareBtn = new QPushButton(trKo("원본 비교"), centerPane);
    compareBtn->setCheckable(true);
    compareBtn->setCursor(Qt::PointingHandCursor);
    compareBtn->setToolTip(trKo("켜는 동안 보정 전 원본을 표시합니다"));

    navRow->addWidget(prevBtn);
    navRow->addWidget(pageBadge);
    navRow->addWidget(nextBtn);
    navRow->addStretch(1);
    navRow->addWidget(compareBtn);
    centerLay->addLayout(navRow);

    auto* previewCanvas = new OcrPreviewCanvas(darkTheme, centerPane);
    centerLay->addWidget(previewCanvas, 1);
    body->addWidget(centerPane, 1);

    // --- Right Pane: Per-Page Adjustment & Options ---
    auto* rightPane = new QWidget(&dialog);
    rightPane->setFixedWidth(280);
    auto* rightLay = new QVBoxLayout(rightPane);
    rightLay->setContentsMargins(0, 0, 0, 0);
    rightLay->setSpacing(10);

    // Card 1: Per-page brightness & contrast
    auto* adjCard = new QFrame(rightPane);
    adjCard->setObjectName(QStringLiteral("startCard"));
    auto* adjLay = new QVBoxLayout(adjCard);
    adjLay->setContentsMargins(14, 14, 14, 14);
    adjLay->setSpacing(10);

    auto* adjTitle = new QLabel(trKo("현재 페이지 보정"), adjCard);
    adjTitle->setProperty("role", QStringLiteral("cardTitle"));
    auto* adjPageLabel = new QLabel(adjCard);
    adjPageLabel->setProperty("role", QStringLiteral("secondary"));
    adjLay->addWidget(adjTitle);
    adjLay->addWidget(adjPageLabel);

    auto* bHeader = new QHBoxLayout();
    bHeader->addWidget(new QLabel(trKo("밝기"), adjCard));
    bHeader->addStretch(1);
    auto* bValueLabel = new QLabel(QStringLiteral("0"), adjCard);
    bValueLabel->setProperty("role", QStringLiteral("secondary"));
    bHeader->addWidget(bValueLabel);
    adjLay->addLayout(bHeader);

    auto* bSlider = new QSlider(Qt::Horizontal, adjCard);
    bSlider->setRange(-100, 100);
    bSlider->setValue(0);
    adjLay->addWidget(bSlider);

    auto* cHeader = new QHBoxLayout();
    cHeader->addWidget(new QLabel(trKo("대비"), adjCard));
    cHeader->addStretch(1);
    auto* cValueLabel = new QLabel(QStringLiteral("0"), adjCard);
    cValueLabel->setProperty("role", QStringLiteral("secondary"));
    cHeader->addWidget(cValueLabel);
    adjLay->addLayout(cHeader);

    auto* cSlider = new QSlider(Qt::Horizontal, adjCard);
    cSlider->setRange(-100, 100);
    cSlider->setValue(0);
    adjLay->addWidget(cSlider);

    auto* presetRow = new QHBoxLayout();
    presetRow->setSpacing(4);
    auto* presetFaintBtn = makeCardButton(trKo("흐린 스캔"), adjCard);
    auto* presetDarkBtn = makeCardButton(trKo("어두운 스캔"), adjCard);
    auto* presetResetBtn = makeCardButton(trKo("원본"), adjCard);
    presetRow->addWidget(presetFaintBtn);
    presetRow->addWidget(presetDarkBtn);
    presetRow->addWidget(presetResetBtn);
    adjLay->addLayout(presetRow);

    auto* applyCheckedBtn = makeCardButton(trKo("선택한 모든 페이지에 적용"), adjCard);
    auto* resetAllBtn = makeCardButton(trKo("전체 보정 초기화"), adjCard);
    adjLay->addWidget(applyCheckedBtn);
    adjLay->addWidget(resetAllBtn);
    rightLay->addWidget(adjCard);

    // Card 2: OCR Options
    auto* optCard = new QFrame(rightPane);
    optCard->setObjectName(QStringLiteral("startCard"));
    auto* optLay = new QVBoxLayout(optCard);
    optLay->setContentsMargins(14, 14, 14, 14);
    optLay->setSpacing(8);

    auto* optTitle = new QLabel(trKo("인식 옵션"), optCard);
    optTitle->setProperty("role", QStringLiteral("cardTitle"));
    auto* preprocessChk = new QCheckBox(trKo("스캔 자동 전처리 (권장)"), optCard);
    preprocessChk->setChecked(true);
    auto* noteLabel = new QLabel(
        trKo("밝기·대비 보정은 OCR 인식용 입력에만 적용되며 원본 페이지 이미지는 바뀌지 않습니다."),
        optCard);
    noteLabel->setWordWrap(true);
    noteLabel->setProperty("role", QStringLiteral("secondary"));
    optLay->addWidget(optTitle);
    optLay->addWidget(preprocessChk);
    optLay->addWidget(noteLabel);
    rightLay->addWidget(optCard);

    rightLay->addStretch(1);
    body->addWidget(rightPane);

    // --- Bottom Footer ---
    auto* footer = new QHBoxLayout();
    footer->setSpacing(8);
    auto* progressBar = new QProgressBar(&dialog);
    progressBar->setRange(0, 100);
    progressBar->setValue(0);
    progressBar->setFixedWidth(200);
    progressBar->setVisible(false);
    auto* statusLabel = new QLabel(&dialog);
    statusLabel->setProperty("role", QStringLiteral("secondary"));

    auto* startBtn = new QPushButton(trKo("OCR 시작"), &dialog);
    startBtn->setProperty("accent", true);
    startBtn->style()->unpolish(startBtn);
    startBtn->style()->polish(startBtn);
    startBtn->setMinimumWidth(104);
    startBtn->setCursor(Qt::PointingHandCursor);

    auto* cancelBtn = new QPushButton(trKo("닫기"), &dialog);
    cancelBtn->setMinimumWidth(78);
    cancelBtn->setCursor(Qt::PointingHandCursor);

    footer->addWidget(progressBar);
    footer->addWidget(statusLabel, 1);
    footer->addWidget(startBtn);
    footer->addWidget(cancelBtn);
    root->addLayout(footer);

    // --- State ---
    QHash<int, PageAdjustment> adjustments;
    QHash<int, QImage> rawCache;
    QVector<int> cacheOrder;
    QThreadPool previewPool;
    previewPool.setMaxThreadCount(1);
    auto alive = std::make_shared<std::atomic<bool>>(true);
    int renderGen = 0;
    bool running = false;
    bool cancelled = false;
    bool succeeded = false;
    QProcess* proc = nullptr;

    auto checkedPages = [&]() {
        QVector<int> pages;
        for (int i = 0; i < pageList->count(); ++i) {
            if (pageList->item(i)->checkState() == Qt::Checked) {
                pages.append(i);
            }
        }
        return pages;
    };

    auto updatePageListLabel = [&](int p) {
        if (p < 0 || p >= pageList->count()) return;
        const PageAdjustment adj = adjustments.value(p);
        pageList->item(p)->setText(
            adj.isNeutral()
                ? QStringLiteral("p.%1").arg(p + 1)
                : trKo("p.%1 · 보정").arg(p + 1));
    };

    auto updateStatusSummary = [&]() {
        if (running) return;
        const int n = checkedPages().size();
        int adjustedCount = 0;
        for (auto it = adjustments.constBegin(); it != adjustments.constEnd(); ++it) {
            if (!it.value().isNeutral()) ++adjustedCount;
        }
        statusLabel->setText(
            adjustedCount > 0
                ? trKo("선택됨: %1페이지 (보정 %2페이지)").arg(n).arg(adjustedCount)
                : trKo("선택됨: %1페이지").arg(n));
        startBtn->setEnabled(n > 0);
    };

    auto redrawPreview = [&]() {
        if (!rawCache.contains(previewPage)) return;
        const QImage& raw = rawCache[previewPage];
        if (compareBtn->isChecked()) {
            previewCanvas->setPreviewImage(raw);
        } else {
            const PageAdjustment adj = adjustments.value(previewPage);
            previewCanvas->setPreviewImage(applyPreviewLut(raw, adj.brightness, adj.contrast));
        }
    };

    auto syncControlsForPage = [&]() {
        const PageAdjustment adj = adjustments.value(previewPage);
        bSlider->blockSignals(true);
        cSlider->blockSignals(true);
        bSlider->setValue(adj.brightness);
        cSlider->setValue(adj.contrast);
        bSlider->blockSignals(false);
        cSlider->blockSignals(false);
        bValueLabel->setText(signedText(adj.brightness));
        cValueLabel->setText(signedText(adj.contrast));
        pageBadge->setText(QStringLiteral("p. %1 / %2").arg(previewPage + 1).arg(pageCount));
        adjPageLabel->setText(trKo("현재: p.%1").arg(previewPage + 1));
        prevBtn->setEnabled(previewPage > 0);
        nextBtn->setEnabled(previewPage + 1 < pageCount);
    };

    QPointer<QDialog> guard(&dialog);
    auto loadPreviewPage = [&](int page) {
        previewPage = std::clamp(page, 0, pageCount - 1);
        syncControlsForPage();
        if (pageList->currentRow() != previewPage) {
            pageList->blockSignals(true);
            pageList->setCurrentRow(previewPage);
            pageList->blockSignals(false);
        }
        if (rawCache.contains(previewPage)) {
            cacheOrder.removeAll(previewPage);
            cacheOrder.append(previewPage);
            redrawPreview();
            return;
        }
        previewCanvas->setLoading();
        const int gen = ++renderGen;
        const int reqPage = previewPage;
        previewPool.start(new OcrPreviewTask(
            pdfPath, reqPage, gen,
            [guard, alive, &rawCache, &cacheOrder, &renderGen, &previewPage, &redrawPreview, previewCanvas](
                int renderedPage, int taskGen, QImage img) {
                if (!alive->load(std::memory_order_acquire)) return;
                QMetaObject::invokeMethod(
                    guard.data(),
                    [guard, alive, &rawCache, &cacheOrder, &renderGen, &previewPage, &redrawPreview,
                     previewCanvas, renderedPage, taskGen, img = std::move(img)]() mutable {
                        if (!alive->load(std::memory_order_acquire) || !guard) return;
                        if (img.isNull()) {
                            if (taskGen == renderGen && renderedPage == previewPage) {
                                previewCanvas->setError(trKo("이 페이지의 미리보기를 만들 수 없습니다."));
                            }
                            return;
                        }
                        rawCache.insert(renderedPage, std::move(img));
                        cacheOrder.removeAll(renderedPage);
                        cacheOrder.append(renderedPage);
                        while (cacheOrder.size() > kMaxPreviewCache) {
                            const int evict = cacheOrder.takeFirst();
                            rawCache.remove(evict);
                        }
                        if (renderedPage == previewPage) {
                            redrawPreview();
                        }
                    },
                    Qt::QueuedConnection);
            }));
    };

    auto setCurrentAdjustment = [&](int b, int c) {
        b = std::clamp(b, -100, 100);
        c = std::clamp(c, -100, 100);
        if (b == 0 && c == 0) {
            adjustments.remove(previewPage);
        } else {
            adjustments.insert(previewPage, PageAdjustment{b, c});
        }
        syncControlsForPage();
        updatePageListLabel(previewPage);
        updateStatusSummary();
        redrawPreview();
    };

    // --- Signal wiring ---
    QObject::connect(pageList, &QListWidget::currentRowChanged, &dialog, [&](int row) {
        if (row >= 0 && row < pageCount && row != previewPage) {
            loadPreviewPage(row);
        }
    });
    QObject::connect(pageList, &QListWidget::itemChanged, &dialog, [&](QListWidgetItem*) {
        updateStatusSummary();
    });
    QObject::connect(prevBtn, &QToolButton::clicked, &dialog, [&]() { loadPreviewPage(previewPage - 1); });
    QObject::connect(nextBtn, &QToolButton::clicked, &dialog, [&]() { loadPreviewPage(previewPage + 1); });
    QObject::connect(compareBtn, &QPushButton::toggled, &dialog, [&](bool) { redrawPreview(); });

    QObject::connect(selAllBtn, &QPushButton::clicked, &dialog, [&]() {
        pageList->blockSignals(true);
        for (int i = 0; i < pageList->count(); ++i) pageList->item(i)->setCheckState(Qt::Checked);
        pageList->blockSignals(false);
        updateStatusSummary();
    });
    QObject::connect(selCurBtn, &QPushButton::clicked, &dialog, [&]() {
        pageList->blockSignals(true);
        for (int i = 0; i < pageList->count(); ++i) {
            pageList->item(i)->setCheckState(i == previewPage ? Qt::Checked : Qt::Unchecked);
        }
        pageList->blockSignals(false);
        updateStatusSummary();
    });
    QObject::connect(selNoneBtn, &QPushButton::clicked, &dialog, [&]() {
        pageList->blockSignals(true);
        for (int i = 0; i < pageList->count(); ++i) pageList->item(i)->setCheckState(Qt::Unchecked);
        pageList->blockSignals(false);
        updateStatusSummary();
    });
    QObject::connect(applyRangeBtn, &QPushButton::clicked, &dialog, [&]() {
        const QVector<int> sel = parseSimplePageSelection(rangeEdit->text(), pageCount);
        if (sel.isEmpty()) {
            QMessageBox::warning(&dialog, trKo("문서 OCR"), trKo("올바른 페이지 범위를 입력하세요."));
            return;
        }
        QSet<int> wanted;
        for (int p : sel) wanted.insert(p);
        pageList->blockSignals(true);
        for (int i = 0; i < pageList->count(); ++i) {
            pageList->item(i)->setCheckState(wanted.contains(i) ? Qt::Checked : Qt::Unchecked);
        }
        pageList->blockSignals(false);
        loadPreviewPage(sel.first());
        updateStatusSummary();
    });

    QObject::connect(bSlider, &QSlider::valueChanged, &dialog, [&](int v) {
        setCurrentAdjustment(v, cSlider->value());
    });
    QObject::connect(cSlider, &QSlider::valueChanged, &dialog, [&](int v) {
        setCurrentAdjustment(bSlider->value(), v);
    });
    QObject::connect(presetFaintBtn, &QPushButton::clicked, &dialog, [&]() { setCurrentAdjustment(10, 35); });
    QObject::connect(presetDarkBtn, &QPushButton::clicked, &dialog, [&]() { setCurrentAdjustment(25, 25); });
    QObject::connect(presetResetBtn, &QPushButton::clicked, &dialog, [&]() { setCurrentAdjustment(0, 0); });
    QObject::connect(applyCheckedBtn, &QPushButton::clicked, &dialog, [&]() {
        const PageAdjustment adj = adjustments.value(previewPage);
        const QVector<int> pages = checkedPages();
        for (int p : pages) {
            if (adj.isNeutral()) {
                adjustments.remove(p);
            } else {
                adjustments.insert(p, adj);
            }
            updatePageListLabel(p);
        }
        updateStatusSummary();
        redrawPreview();
    });
    QObject::connect(resetAllBtn, &QPushButton::clicked, &dialog, [&]() {
        adjustments.clear();
        for (int i = 0; i < pageList->count(); ++i) updatePageListLabel(i);
        syncControlsForPage();
        updateStatusSummary();
        redrawPreview();
    });

    QObject::connect(cancelBtn, &QPushButton::clicked, &dialog, [&]() {
        cancelled = true;
        if (proc && proc->state() != QProcess::NotRunning) {
            proc->kill();
            proc->waitForFinished(2000);
        }
        dialog.reject();
    });

    QObject::connect(startBtn, &QPushButton::clicked, &dialog, [&]() {
        const QVector<int> pages = checkedPages();
        if (pages.isEmpty()) {
            QMessageBox::warning(&dialog, trKo("문서 OCR"), trKo("인식할 페이지를 하나 이상 선택하세요."));
            return;
        }

        running = true;
        cancelled = false;
        startBtn->setEnabled(false);
        cancelBtn->setText(trKo("취소"));
        leftPane->setEnabled(false);
        rightPane->setEnabled(false);
        progressBar->setVisible(true);
        progressBar->setRange(0, pages.size());
        progressBar->setValue(0);
        statusLabel->setText(trKo("OCR 준비 중..."));

        QString program, workDir;
        QStringList args;
        resolveOcrWorkerCommand(program, args, workDir);
        proc = new QProcess(&dialog);
        if (!workDir.isEmpty()) proc->setWorkingDirectory(workDir);

        auto lineBuf = std::make_shared<QByteArray>();
        auto errBuf = std::make_shared<QByteArray>();
        auto ocrOps = std::make_shared<QJsonArray>();

        QObject::connect(proc, &QProcess::readyReadStandardError, &dialog, [proc, errBuf]() {
            if (proc) errBuf->append(proc->readAllStandardError());
        });

        QObject::connect(proc, &QProcess::readyReadStandardOutput, &dialog, [&, lineBuf, ocrOps, pages]() {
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
                        ocrOps->append(QJsonObject{
                            {QStringLiteral("action"), QStringLiteral("ocr")},
                            {QStringLiteral("page"), p},
                            {QStringLiteral("items"), items},
                        });
                    }
                    const int done = progressBar->value() + 1;
                    progressBar->setValue(std::min(done, progressBar->maximum()));
                    statusLabel->setText(trKo("%1 / %2 페이지 인식 완료").arg(done).arg(pages.size()));
                } else if (type == QStringLiteral("error")) {
                    statusLabel->setText(obj.value(QStringLiteral("message")).toString());
                }
            }
        });

        QObject::connect(proc, &QProcess::errorOccurred, &dialog, [&, lineBuf, ocrOps](QProcess::ProcessError e) {
            if (e != QProcess::FailedToStart) return;
            proc->deleteLater();
            proc = nullptr;
            running = false;
            QMessageBox::warning(&dialog, trKo("문서 OCR"), trKo("OCR 워커를 시작할 수 없습니다."));
            dialog.reject();
        });

        QObject::connect(proc, &QProcess::finished, &dialog, [&, lineBuf, errBuf, ocrOps](int code, QProcess::ExitStatus st) {
            const QJsonArray collected = *ocrOps;
            const QString stderrText = QString::fromUtf8(*errBuf).trimmed();
            proc->deleteLater();
            proc = nullptr;
            running = false;
            if (cancelled) return;
            if (code != 0 || st != QProcess::NormalExit) {
                QString msg = statusLabel->text();
                if (msg.isEmpty() || msg == trKo("OCR 준비 중...")) {
                    msg = stderrText.isEmpty() ? trKo("OCR 작업에 실패했습니다.") : stderrText;
                }
                QMessageBox::warning(&dialog, trKo("문서 OCR"), msg);
                dialog.reject();
                return;
            }
            if (collected.isEmpty()) {
                QMessageBox::information(&dialog, trKo("문서 OCR"), trKo("인식된 텍스트가 없습니다."));
                dialog.reject();
                return;
            }
            if (onApplyOcrOps) {
                onApplyOcrOps(collected);
                succeeded = true;
                dialog.accept();
                return;
            }
            QJsonObject reply;
            QString err;
            const QJsonObject req{
                {QStringLiteral("source"), pdfPath},
                {QStringLiteral("in_place"), true},
                {QStringLiteral("operations"), collected},
            };
            if (!runEditorWorkerSync(&dialog, req, &reply, &err)) {
                QMessageBox::warning(&dialog, trKo("문서 OCR"), err);
                dialog.reject();
                return;
            }
            succeeded = true;
            QMessageBox::information(
                &dialog, trKo("문서 OCR"),
                trKo("%1페이지에 검색 가능한 텍스트를 저장했습니다.").arg(collected.size()));
            dialog.accept();
        });

        QJsonArray jsonPages;
        QJsonObject adjJson;
        for (int p : pages) {
            jsonPages.append(p);
            const PageAdjustment adj = adjustments.value(p);
            if (!adj.isNeutral()) {
                adjJson.insert(QString::number(p), QJsonObject{
                    {QStringLiteral("brightness"), adj.brightness},
                    {QStringLiteral("contrast"), adj.contrast},
                });
            }
        }
        QJsonObject job{
            {QStringLiteral("path"), pdfPath},
            {QStringLiteral("pages"), jsonPages},
            {QStringLiteral("engine"), QStringLiteral("rapidocr")},
            {QStringLiteral("preprocess"), preprocessChk->isChecked()},
        };
        if (!adjJson.isEmpty()) {
            job.insert(QStringLiteral("page_adjustments"), adjJson);
        }
        const QString pw = PdfBridge::instance().passwordFor(pdfPath);
        if (!pw.isEmpty()) {
            job.insert(QStringLiteral("password"), pw);
        }
        proc->start(program, args);
        proc->write(QJsonDocument(job).toJson(QJsonDocument::Compact) + '\n');
        proc->closeWriteChannel();
    });

    QObject::connect(&dialog, &QDialog::finished, &dialog, [&](int) {
        cancelled = true;
        if (proc && proc->state() != QProcess::NotRunning) {
            proc->kill();
            proc->waitForFinished(2000);
        }
    });

    updateStatusSummary();
    loadPreviewPage(previewPage);
    dialog.exec();
    alive->store(false, std::memory_order_release);
    previewPool.clear();
    previewPool.waitForDone();
    return succeeded;
}
