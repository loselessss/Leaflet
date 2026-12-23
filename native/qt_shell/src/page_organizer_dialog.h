#pragma once

#include "fluent_icons.h"
#include "fluent_theme.h"
#include "pdf_tools_dialogs.h"
#include "raster_pool.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QDialog>
#include <QFileDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QMetaObject>
#include <QPainter>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QTemporaryDir>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>

inline QPixmap frameOrganizerThumbnail(const QImage& raw, bool darkTheme) {
    if (raw.isNull()) return {};
    constexpr int kBoxW = 136;
    constexpr int kBoxH = 184;
    constexpr int kPad = 6;
    const QImage scaled = raw.scaled(
        kBoxW - kPad * 2, kBoxH - kPad * 2,
        Qt::KeepAspectRatio, Qt::SmoothTransformation);
    QPixmap canvas(kBoxW, kBoxH);
    canvas.fill(Qt::transparent);
    QPainter p(&canvas);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    const int x = (kBoxW - scaled.width()) / 2;
    const int y = (kBoxH - scaled.height()) / 2;
    p.setPen(Qt::NoPen);
    p.setBrush(darkTheme ? QColor(0, 0, 0, 110) : QColor(0, 0, 0, 28));
    p.drawRoundedRect(QRect(x + 1, y + 2, scaled.width(), scaled.height()), 3, 3);
    p.fillRect(QRect(x, y, scaled.width(), scaled.height()), Qt::white);
    p.drawImage(x, y, scaled);
    p.setPen(QPen(darkTheme ? QColor(255, 255, 255, 36) : QColor(0, 0, 0, 32), 1));
    p.setBrush(Qt::NoBrush);
    p.drawRect(QRect(x, y, scaled.width() - 1, scaled.height() - 1));
    return canvas;
}

inline bool showPageOrganizerDialog(
    QWidget* parent,
    const QString& pdfPath,
    int initialPageCount,
    bool darkTheme = false,
    const std::function<void()>& onSavedInPlace = nullptr) {
    if (pdfPath.isEmpty() || initialPageCount <= 0) return false;

    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        QMessageBox::warning(parent, QStringLiteral("페이지 구성기"), QStringLiteral("임시 폴더를 만들 수 없습니다."));
        return false;
    }
    const QString sourceCopy = tmp.filePath(QStringLiteral("source.pdf"));
    if (!QFile::copy(pdfPath, sourceCopy)) {
        QMessageBox::warning(parent, QStringLiteral("페이지 구성기"), QStringLiteral("작업 복사본을 만들 수 없습니다."));
        return false;
    }

    QDialog dialog(parent);
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    dialog.setWindowTitle(QStringLiteral("페이지 구성기 · ") + QFileInfo(pdfPath).fileName());
    dialog.resize(1040, 720);
    dialog.setObjectName(QStringLiteral("pageOrganizerDialog"));
    applyWindowDarkTitleBar(&dialog, darkTheme);

    const QString bgCanvas = darkTheme ? QStringLiteral("#1b1b1b") : QStringLiteral("#f3f3f3");
    const QString bgSurface = darkTheme ? QStringLiteral("#262626") : QStringLiteral("#ffffff");
    const QString borderCol = darkTheme ? QStringLiteral("#383838") : QStringLiteral("#e2e2e2");
    const QString hoverBg = darkTheme ? QStringLiteral("#2e353d") : QStringLiteral("#f5f9fd");
    const QString hoverBorder = darkTheme ? QStringLiteral("#4d7ea8") : QStringLiteral("#9ac3e8");
    const QString selBg = darkTheme ? QStringLiteral("#1e3348") : QStringLiteral("#e6f1fb");
    const QString selBorder = darkTheme ? QStringLiteral("#4cc2ff") : QStringLiteral("#0f6cbd");
    const QString textMain = darkTheme ? QStringLiteral("#f2f2f2") : QStringLiteral("#1f1f1f");
    const QString textSub = darkTheme ? QStringLiteral("#b3b3b3") : QStringLiteral("#616161");
    const QString btnHover = darkTheme ? QStringLiteral("rgba(255,255,255,0.08)") : QStringLiteral("rgba(0,0,0,0.05)");
    const QString btnPress = darkTheme ? QStringLiteral("rgba(255,255,255,0.12)") : QStringLiteral("rgba(0,0,0,0.09)");
    const QColor iconColor = darkTheme ? QColor(QStringLiteral("#ececec")) : QColor(QStringLiteral("#2b2b2b"));

    dialog.setStyleSheet(QStringLiteral(R"(
        QDialog#pageOrganizerDialog {
            background: %1;
            color: %7;
        }
        QFrame#organizerHeader {
            background: %2;
            border-bottom: 1px solid %3;
        }
        QFrame#organizerBar {
            background: %2;
            border-bottom: 1px solid %3;
        }
        QFrame#organizerFooter {
            background: %2;
            border-top: 1px solid %3;
        }
        QFrame#organizerSep {
            background: %3;
            max-width: 1px;
            min-width: 1px;
            margin: 5px 4px;
        }
        QToolButton#organizerBtn {
            background: transparent;
            border: 1px solid transparent;
            border-radius: 6px;
            padding: 4px 10px;
            min-height: 28px;
            color: %7;
            font-size: 12px;
        }
        QToolButton#organizerBtn:hover {
            background: %9;
        }
        QToolButton#organizerBtn:pressed {
            background: %10;
        }
        QToolButton#organizerBtn:disabled {
            color: %8;
        }
        QListWidget#organizerGrid {
            background: %1;
            border: 0;
            padding: 16px;
            outline: 0;
        }
        QListWidget#organizerGrid::item {
            background: %2;
            border: 1px solid %3;
            border-radius: 10px;
            padding: 8px 6px 6px 6px;
            margin: 4px;
            color: %7;
            font-size: 12px;
        }
        QListWidget#organizerGrid::item:hover {
            background: %4;
            border-color: %5;
        }
        QListWidget#organizerGrid::item:selected {
            background: %6;
            border: 2px solid %11;
            color: %7;
            font-weight: 600;
        }
    )").arg(bgCanvas, bgSurface, borderCol, hoverBg, hoverBorder, selBg,
            textMain, textSub, btnHover, btnPress, selBorder));

    auto* rootLayout = new QVBoxLayout(&dialog);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    // 1. Header
    auto* header = new QFrame(&dialog);
    header->setObjectName(QStringLiteral("organizerHeader"));
    auto* headerLayout = new QVBoxLayout(header);
    headerLayout->setContentsMargins(20, 14, 20, 12);
    headerLayout->setSpacing(2);
    auto* titleLbl = new QLabel(QStringLiteral("페이지 구성기"), header);
    QFont titleFont = titleLbl->font();
    titleFont.setPointSize(13);
    titleFont.setBold(true);
    titleLbl->setFont(titleFont);
    titleLbl->setStyleSheet(QStringLiteral("color: %1;").arg(textMain));
    auto* subtitleLbl = new QLabel(header);
    subtitleLbl->setStyleSheet(QStringLiteral("color: %1; font-size: 12px;").arg(textSub));
    headerLayout->addWidget(titleLbl);
    headerLayout->addWidget(subtitleLbl);
    rootLayout->addWidget(header);

    // 2. Command bar
    auto* bar = new QFrame(&dialog);
    bar->setObjectName(QStringLiteral("organizerBar"));
    auto* barLayout = new QHBoxLayout(bar);
    barLayout->setContentsMargins(14, 6, 14, 6);
    barLayout->setSpacing(2);

    auto makeBtn = [&](const QString& iconName, const QString& label, const QString& tip) {
        auto* btn = new QToolButton(bar);
        btn->setObjectName(QStringLiteral("organizerBtn"));
        btn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        btn->setIcon(fluentIcon(iconName, iconColor, 16));
        btn->setIconSize(QSize(16, 16));
        btn->setText(label);
        btn->setToolTip(tip);
        barLayout->addWidget(btn);
        return btn;
    };
    auto addSep = [&]() {
        auto* sep = new QFrame(bar);
        sep->setObjectName(QStringLiteral("organizerSep"));
        sep->setFixedHeight(20);
        barLayout->addWidget(sep);
    };

    auto* rotLeftBtn = makeBtn(QStringLiteral("rotate_ccw"), QStringLiteral("왼쪽 회전"), QStringLiteral("선택한 페이지를 반시계 방향으로 90° 회전"));
    auto* rotRightBtn = makeBtn(QStringLiteral("rotate_cw"), QStringLiteral("오른쪽 회전"), QStringLiteral("선택한 페이지를 시계 방향으로 90° 회전"));
    addSep();
    auto* blankBtn = makeBtn(QStringLiteral("pages"), QStringLiteral("빈 페이지"), QStringLiteral("선택한 페이지 뒤에 빈 페이지 추가"));
    auto* insertBtn = makeBtn(QStringLiteral("open"), QStringLiteral("PDF 삽입(병합)..."), QStringLiteral("다른 PDF 파일 하나 또는 여러 개를 순서대로 삽입하여 병합"));
    auto* extractBtn = makeBtn(QStringLiteral("external"), QStringLiteral("선택 추출..."), QStringLiteral("선택한 페이지들을 새 PDF 파일로 저장"));
    auto* splitBtn = makeBtn(QStringLiteral("copy"), QStringLiteral("범위 분할..."), QStringLiteral("페이지 범위를 지정해 여러 PDF 파일로 분할"));
    auto* deleteBtn = makeBtn(QStringLiteral("delete"), QStringLiteral("삭제"), QStringLiteral("선택한 페이지 삭제"));
    barLayout->addStretch(1);
    auto* undoBtn = makeBtn(QStringLiteral("back"), QStringLiteral("실행 취소"), QStringLiteral("이전 작업 취소"));
    auto* redoBtn = makeBtn(QStringLiteral("external"), QStringLiteral("다시 실행"), QStringLiteral("취소한 작업 다시 실행"));
    rootLayout->addWidget(bar);

    // 3. Thumbnail grid
    auto* list = new QListWidget(&dialog);
    list->setObjectName(QStringLiteral("organizerGrid"));
    list->setViewMode(QListView::IconMode);
    list->setIconSize(QSize(136, 184));
    list->setGridSize(QSize(168, 224));
    list->setResizeMode(QListView::Adjust);
    list->setMovement(QListView::Snap);
    list->setDragDropMode(QAbstractItemView::InternalMove);
    list->setSelectionMode(QAbstractItemView::ExtendedSelection);
    list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    list->setSpacing(8);
    list->setUniformItemSizes(true);
    rootLayout->addWidget(list, 1);

    // 4. Footer
    auto* footer = new QFrame(&dialog);
    footer->setObjectName(QStringLiteral("organizerFooter"));
    auto* footerLayout = new QHBoxLayout(footer);
    footerLayout->setContentsMargins(20, 10, 20, 12);
    footerLayout->setSpacing(8);
    auto* dirtyLbl = new QLabel(footer);
    dirtyLbl->setStyleSheet(QStringLiteral("color: %1; font-size: 12px;").arg(textSub));
    auto* saveAsBtn = new QPushButton(QStringLiteral("다른 이름으로 저장..."), footer);
    auto* cancelBtn = new QPushButton(QStringLiteral("취소"), footer);
    auto* applyBtn = new QPushButton(QStringLiteral("저장 (적용)"), footer);
    applyBtn->setProperty("accent", true);
    applyBtn->setDefault(true);
    footerLayout->addWidget(dirtyLbl);
    footerLayout->addStretch(1);
    footerLayout->addWidget(saveAsBtn);
    footerLayout->addWidget(cancelBtn);
    footerLayout->addWidget(applyBtn);
    rootLayout->addWidget(footer);

    QJsonArray history;
    int cursor = 0;
    int revision = 0;
    int currentPageCount = initialPageCount;
    QString currentPdf = sourceCopy;
    bool modifiedSaved = false;
    auto thumbToken = std::make_shared<std::atomic<int>>(1);
    const QString docFileName = QFileInfo(pdfPath).fileName();

    auto selectedPages = [&]() {
        QList<int> pages;
        for (int r = 0; r < list->count(); ++r) {
            if (list->item(r)->isSelected()) pages.append(r);
        }
        std::sort(pages.begin(), pages.end());
        return pages;
    };

    auto syncStatus = [&]() {
        const int sel = selectedPages().size();
        const QString selText = sel > 0
                                    ? QStringLiteral(" · %1쪽 선택됨").arg(sel)
                                    : QString();
        subtitleLbl->setText(QStringLiteral("%1 · 총 %2쪽%3 · 드래그하여 순서를 바꿀 수 있습니다")
                                 .arg(docFileName)
                                 .arg(currentPageCount)
                                 .arg(selText));
        rotLeftBtn->setEnabled(sel > 0);
        rotRightBtn->setEnabled(sel > 0);
        extractBtn->setEnabled(sel > 0);
        deleteBtn->setEnabled(sel > 0 && sel < currentPageCount);
        undoBtn->setEnabled(cursor > 0);
        redoBtn->setEnabled(cursor < history.size());
        dirtyLbl->setText(cursor > 0
                              ? QStringLiteral("미저장 변경 %1건").arg(cursor)
                              : QStringLiteral("변경 사항 없음"));
    };

    auto prefixOps = [&](int n) {
        QJsonArray out;
        for (int i = 0; i < n && i < history.size(); ++i) out.append(history.at(i));
        return out;
    };

    auto reloadThumbs = [&]() {
        const int gen = thumbToken->fetch_add(1, std::memory_order_relaxed) + 1;
        list->blockSignals(true);
        list->clear();
        for (int p = 0; p < currentPageCount; ++p) {
            auto* item = new QListWidgetItem(QString::number(p + 1), list);
            item->setData(Qt::UserRole, p);
            item->setSizeHint(QSize(158, 214));
            item->setTextAlignment(Qt::AlignHCenter | Qt::AlignBottom);
        }
        list->blockSignals(false);
        syncStatus();

        QPointer<QListWidget> targetList(list);
        const QString pdfForThumbs = currentPdf;
        for (int p = 0; p < currentPageCount; ++p) {
            RasterWorkerPool::instance().enqueueRenderBgra(
                2,
                QStringLiteral("구성기 · p.%1").arg(p + 1),
                pdfForThumbs,
                p,
                0.7f,
                280,
                false,
                [thumbToken, gen]() { return thumbToken->load(std::memory_order_relaxed) != gen; },
                [targetList, thumbToken, gen, p, darkTheme](QImage img) {
                    if (img.isNull() || thumbToken->load(std::memory_order_relaxed) != gen) return;
                    QMetaObject::invokeMethod(
                        qApp,
                        [targetList, thumbToken, gen, p, darkTheme, img = std::move(img)]() {
                            if (!targetList || thumbToken->load(std::memory_order_relaxed) != gen) return;
                            if (p >= 0 && p < targetList->count()) {
                                targetList->item(p)->setIcon(QIcon(frameOrganizerThumbnail(img, darkTheme)));
                            }
                        },
                        Qt::QueuedConnection);
                });
        }
    };

    auto applyOps = [&](const QJsonArray& ops, bool append) {
        const QString output = tmp.filePath(QStringLiteral("rev_%1.pdf").arg(++revision));
        QJsonObject reply;
        QString err;
        const QJsonObject req{
            {QStringLiteral("source"), sourceCopy},
            {QStringLiteral("output"), output},
            {QStringLiteral("operations"), ops},
        };
        if (!runEditorWorkerSync(&dialog, req, &reply, &err)) {
            QMessageBox::warning(&dialog, QStringLiteral("페이지 구성기"), err);
            return false;
        }
        currentPdf = output;
        currentPageCount = reply.value(QStringLiteral("pages")).toInt(currentPageCount);
        if (append) history = ops;
        cursor = static_cast<int>(ops.size());
        reloadThumbs();
        return true;
    };

    QObject::connect(list, &QListWidget::itemSelectionChanged, &dialog, syncStatus);

    QObject::connect(list->model(), &QAbstractItemModel::rowsMoved, &dialog, [&]() {
        QJsonArray order;
        bool changed = false;
        for (int i = 0; i < list->count(); ++i) {
            const int orig = list->item(i)->data(Qt::UserRole).toInt();
            order.append(orig);
            if (orig != i) changed = true;
        }
        if (!changed) return;
        QJsonArray next = prefixOps(cursor);
        next.append(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("reorder_pages")},
            {QStringLiteral("order"), order},
        });
        applyOps(next, true);
    });

    QObject::connect(rotLeftBtn, &QToolButton::clicked, &dialog, [&]() {
        const auto pages = selectedPages();
        if (pages.isEmpty()) return;
        QJsonArray arr;
        for (int p : pages) arr.append(p);
        QJsonArray next = prefixOps(cursor);
        next.append(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("rotate_pages")},
            {QStringLiteral("pages"), arr},
            {QStringLiteral("degrees"), -90},
        });
        applyOps(next, true);
    });
    QObject::connect(rotRightBtn, &QToolButton::clicked, &dialog, [&]() {
        const auto pages = selectedPages();
        if (pages.isEmpty()) return;
        QJsonArray arr;
        for (int p : pages) arr.append(p);
        QJsonArray next = prefixOps(cursor);
        next.append(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("rotate_pages")},
            {QStringLiteral("pages"), arr},
            {QStringLiteral("degrees"), 90},
        });
        applyOps(next, true);
    });
    QObject::connect(blankBtn, &QToolButton::clicked, &dialog, [&]() {
        const auto pages = selectedPages();
        const int at = pages.isEmpty() ? currentPageCount : (pages.last() + 1);
        QJsonArray next = prefixOps(cursor);
        next.append(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("insert_blank")},
            {QStringLiteral("at"), at},
        });
        applyOps(next, true);
    });
    QObject::connect(insertBtn, &QToolButton::clicked, &dialog, [&]() {
        const QStringList files = QFileDialog::getOpenFileNames(
            &dialog, QStringLiteral("삽입(병합)할 PDF 선택"), QString(), QStringLiteral("PDF 파일 (*.pdf)"));
        if (files.isEmpty()) return;
        const auto pages = selectedPages();
        int after = pages.isEmpty() ? (currentPageCount - 1) : pages.last();
        QJsonArray next = prefixOps(cursor);
        int insertedTotal = 0;
        for (const QString& file : files) {
            const QString copy = tmp.filePath(QStringLiteral("ins_%1.pdf").arg(++revision));
            if (!QFile::copy(file, copy)) continue;
            next.append(QJsonObject{
                {QStringLiteral("action"), QStringLiteral("insert")},
                {QStringLiteral("page"), after + insertedTotal},
                {QStringLiteral("file"), copy},
            });
            // Subsequent multi-file inserts append cleanly to the end if we inspect page count via applyOps per file.
            if (!applyOps(next, true)) return;
            next = prefixOps(cursor);
            after = currentPageCount - 1;
            insertedTotal = 0;
        }
    });
    QObject::connect(extractBtn, &QToolButton::clicked, &dialog, [&]() {
        const auto pages = selectedPages();
        if (pages.isEmpty()) return;
        QString dest = QFileDialog::getSaveFileName(
            &dialog, QStringLiteral("선택 페이지 추출"), QString(), QStringLiteral("PDF 파일 (*.pdf)"));
        if (dest.isEmpty()) return;
        if (!dest.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive)) dest += QStringLiteral(".pdf");
        QJsonArray arr;
        for (int p : pages) arr.append(p);
        QString err;
        if (!runEditorWorkerSync(&dialog, QJsonObject{
                {QStringLiteral("tool"), QStringLiteral("extract")},
                {QStringLiteral("source"), currentPdf},
                {QStringLiteral("pages"), arr},
                {QStringLiteral("output"), dest},
            }, nullptr, &err)) {
            QMessageBox::warning(&dialog, QStringLiteral("페이지 구성기"), err);
            return;
        }
        QMessageBox::information(&dialog, QStringLiteral("페이지 구성기"),
                                 QStringLiteral("%1쪽을 추출했습니다.").arg(pages.size()));
    });
    QObject::connect(splitBtn, &QToolButton::clicked, &dialog, [&]() {
        showSplitPdfDialog(&dialog, currentPdf, currentPageCount);
    });
    QObject::connect(deleteBtn, &QToolButton::clicked, &dialog, [&]() {
        const auto pages = selectedPages();
        if (pages.isEmpty()) return;
        if (pages.size() >= currentPageCount) {
            QMessageBox::warning(&dialog, QStringLiteral("페이지 구성기"), QStringLiteral("마지막 페이지는 삭제할 수 없습니다."));
            return;
        }
        QJsonArray arr;
        for (int p : pages) arr.append(p);
        QJsonArray next = prefixOps(cursor);
        next.append(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("delete_pages")},
            {QStringLiteral("pages"), arr},
        });
        applyOps(next, true);
    });
    QObject::connect(undoBtn, &QToolButton::clicked, &dialog, [&]() {
        if (cursor > 0) applyOps(prefixOps(cursor - 1), false);
    });
    QObject::connect(redoBtn, &QToolButton::clicked, &dialog, [&]() {
        if (cursor < history.size()) applyOps(prefixOps(cursor + 1), false);
    });
    QObject::connect(saveAsBtn, &QPushButton::clicked, &dialog, [&]() {
        QString dest = QFileDialog::getSaveFileName(
            &dialog, QStringLiteral("다른 이름으로 저장"), QString(), QStringLiteral("PDF 파일 (*.pdf)"));
        if (dest.isEmpty()) return;
        if (!dest.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive)) dest += QStringLiteral(".pdf");
        QString err;
        if (!runEditorWorkerSync(&dialog, QJsonObject{
                {QStringLiteral("source"), sourceCopy},
                {QStringLiteral("output"), dest},
                {QStringLiteral("operations"), prefixOps(cursor)},
            }, nullptr, &err)) {
            QMessageBox::warning(&dialog, QStringLiteral("페이지 구성기"), err);
            return;
        }
        QMessageBox::information(&dialog, QStringLiteral("페이지 구성기"), QStringLiteral("저장을 완료했습니다."));
    });
    QObject::connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    QObject::connect(applyBtn, &QPushButton::clicked, &dialog, [&]() {
        if (cursor == 0) {
            dialog.accept();
            return;
        }
        QJsonObject reply;
        QString err;
        if (!runEditorWorkerSync(&dialog, QJsonObject{
                {QStringLiteral("source"), pdfPath},
                {QStringLiteral("in_place"), true},
                {QStringLiteral("operations"), prefixOps(cursor)},
            }, &reply, &err)) {
            QMessageBox::warning(&dialog, QStringLiteral("페이지 구성기"), err);
            return;
        }
        modifiedSaved = true;
        if (onSavedInPlace) onSavedInPlace();
        dialog.accept();
    });

    reloadThumbs();
    dialog.exec();
    thumbToken->fetch_add(1, std::memory_order_relaxed);
    return modifiedSaved;
}
