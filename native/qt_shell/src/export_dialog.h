#pragma once
#include "i18n.h"
#include "page_organizer_dialog.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMetaObject>
#include <QPointer>
#include <QPushButton>
#include <QScrollBar>
#include <QSet>
#include <QStackedWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <atomic>
#include <memory>

inline bool showExportDialog(
    QWidget* parent,
    const QString& pdfPath,
    int pageCount,
    int currentPage = 0,
    bool darkTheme = false,
    const QString& displayFileName = QString()) {
    if (pdfPath.isEmpty() || pageCount <= 0) return false;

    const QString docFileName = displayFileName.isEmpty() ? QFileInfo(pdfPath).fileName() : displayFileName;
    const QString docStem = QFileInfo(docFileName).completeBaseName();

    QDialog dialog(parent);
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    dialog.setWindowTitle(trKo("내보내기 · ") + docFileName);
    dialog.resize(1040, 720);
    dialog.setObjectName(QStringLiteral("exportDialog"));
    applyWindowDarkTitleBar(&dialog, darkTheme);

    const QString bgCanvas = darkTheme ? QStringLiteral("#1b1b1b") : QStringLiteral("#f3f3f3");
    const QString bgSurface = darkTheme ? QStringLiteral("#262626") : QStringLiteral("#ffffff");
    const QString borderCol = darkTheme ? QStringLiteral("#383838") : QStringLiteral("#e2e2e2");
    const QString textMain = darkTheme ? QStringLiteral("#f2f2f2") : QStringLiteral("#1f1f1f");
    const QString textSub = darkTheme ? QStringLiteral("#b3b3b3") : QStringLiteral("#616161");
    const QString btnHover = darkTheme ? QStringLiteral("rgba(255,255,255,0.08)") : QStringLiteral("rgba(0,0,0,0.05)");
    const QString btnPress = darkTheme ? QStringLiteral("rgba(255,255,255,0.12)") : QStringLiteral("rgba(0,0,0,0.09)");
    const QColor iconColor = darkTheme ? QColor(QStringLiteral("#ececec")) : QColor(QStringLiteral("#2b2b2b"));

    dialog.setStyleSheet(QStringLiteral(R"(
        QDialog#exportDialog {
            background: %1;
            color: %4;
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
            margin: 5px 6px;
        }
        QPushButton[exportModeChip="true"] {
            background: transparent;
            border: 1px solid %3;
            border-radius: 6px;
            padding: 5px 14px;
            min-height: 24px;
            color: %4;
            font-weight: 500;
        }
        QPushButton[exportModeChip="true"]:hover {
            background: %5;
            color: %4;
        }
        QPushButton[exportModeChip="true"]:pressed {
            background: %6;
            color: %4;
        }
        QPushButton[exportModeChip="true"]:checked {
            background: #0f6cbd;
            border-color: #0f6cbd;
            color: #ffffff;
        }
        QPushButton[exportModeChip="true"]:checked:hover {
            background: #115ea3;
            border-color: #115ea3;
            color: #ffffff;
        }
        QToolButton#organizerBtn {
            background: transparent;
            border: 1px solid transparent;
            border-radius: 6px;
            min-width: 32px;
            max-width: 32px;
            min-height: 28px;
            max-height: 28px;
            padding: 0;
            color: %4;
        }
        QToolButton#organizerBtn:hover {
            background: %5;
        }
        QToolButton#organizerBtn:pressed {
            background: %6;
        }
        QToolButton#organizerBtn::menu-indicator {
            image: none;
            width: 0;
        }
        QListWidget#organizerGrid {
            background: %1;
            border: 0;
            padding: 16px;
            outline: 0;
        }
        QListWidget#organizerGrid::item {
            background: transparent;
            border: 0;
            padding: 0;
            margin: 0;
        }
    )").arg(bgCanvas, bgSurface, borderCol, textMain, btnHover, btnPress));

    auto* rootLayout = new QVBoxLayout(&dialog);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    // 1. Header
    auto* header = new QFrame(&dialog);
    header->setObjectName(QStringLiteral("organizerHeader"));
    auto* headerLayout = new QVBoxLayout(header);
    headerLayout->setContentsMargins(20, 14, 20, 12);
    headerLayout->setSpacing(2);
    auto* titleLbl = new QLabel(trKo("내보내기"), header);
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

    // 2. Mode & Selection bar
    auto* bar = new QFrame(&dialog);
    bar->setObjectName(QStringLiteral("organizerBar"));
    auto* barLayout = new QHBoxLayout(bar);
    barLayout->setContentsMargins(16, 7, 16, 7);
    barLayout->setSpacing(6);

    auto* modeGroup = new QButtonGroup(bar);
    modeGroup->setExclusive(true);
    auto makeModeChip = [&](const QString& label, int id) {
        auto* btn = new QPushButton(label, bar);
        btn->setProperty("exportModeChip", true);
        btn->setCheckable(true);
        btn->setAutoDefault(false);
        btn->setCursor(Qt::PointingHandCursor);
        QFont f = btn->font();
        f.setWeight(QFont::DemiBold);
        btn->setMinimumWidth(QFontMetrics(f).horizontalAdvance(label) + 34);
        btn->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
        modeGroup->addButton(btn, id);
        barLayout->addWidget(btn);
        return btn;
    };
    auto* imgModeBtn = makeModeChip(trKo("페이지 이미지"), 0);
    makeModeChip(trKo("텍스트"), 1);
    makeModeChip(trKo("원본 이미지 추출"), 2);
    imgModeBtn->setChecked(true);

    auto* sep = new QFrame(bar);
    sep->setObjectName(QStringLiteral("organizerSep"));
    sep->setFixedHeight(20);
    barLayout->addWidget(sep);

    auto* selectBtn = new QToolButton(bar);
    selectBtn->setObjectName(QStringLiteral("organizerBtn"));
    selectBtn->setIcon(fluentIcon(QStringLiteral("select_all"), iconColor, 18));
    selectBtn->setIconSize(QSize(18, 18));
    selectBtn->setToolTip(trKo("페이지 선택 도구"));
    selectBtn->setPopupMode(QToolButton::InstantPopup);
    auto* selectMenu = new QMenu(selectBtn);
    auto* selAllAct = selectMenu->addAction(trKo("전체 선택 (Ctrl+A)"));
    auto* selCurAct = selectMenu->addAction(trKo("현재 쪽 (p.%1)").arg(std::clamp(currentPage, 0, pageCount - 1) + 1));
    auto* selOddAct = selectMenu->addAction(trKo("홀수 쪽 선택"));
    auto* selEvenAct = selectMenu->addAction(trKo("짝수 쪽 선택"));
    auto* selInvertAct = selectMenu->addAction(trKo("선택 반전"));
    selectMenu->addSeparator();
    auto* selNoneAct = selectMenu->addAction(trKo("선택 해제"));
    selectBtn->setMenu(selectMenu);
    barLayout->addWidget(selectBtn);

    auto* rangeEdit = new QLineEdit(bar);
    rangeEdit->setPlaceholderText(trKo("범위 예: 1-3, 5"));
    rangeEdit->setFixedWidth(145);
    auto* applyRangeBtn = new QPushButton(trKo("선택 적용"), bar);
    applyRangeBtn->setAutoDefault(false);
    barLayout->addWidget(rangeEdit);
    barLayout->addWidget(applyRangeBtn);
    barLayout->addStretch(1);
    rootLayout->addWidget(bar);

    // 3. Read-only Page Thumbnail Grid (reuses OrganizerGridList & OrganizerCardDelegate)
    auto* list = new OrganizerGridList(darkTheme, &dialog);
    list->setObjectName(QStringLiteral("organizerGrid"));
    list->setViewMode(QListView::IconMode);
    list->setGridSize(QSize(172, 234));
    list->setResizeMode(QListView::Adjust);
    list->setMovement(QListView::Static);
    list->setDragEnabled(false);
    list->setAcceptDrops(false);
    list->setDragDropMode(QAbstractItemView::NoDragDrop);
    list->setSelectionMode(QAbstractItemView::ExtendedSelection);
    list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    list->setMouseTracking(true);
    list->setSpacing(6);
    list->setUniformItemSizes(true);
    list->setItemDelegate(new OrganizerCardDelegate(darkTheme, list));
    rootLayout->addWidget(list, 1);

    // 4. Footer with per-mode options
    auto* footer = new QFrame(&dialog);
    footer->setObjectName(QStringLiteral("organizerFooter"));
    auto* footerOuter = new QVBoxLayout(footer);
    footerOuter->setContentsMargins(20, 10, 20, 12);
    footerOuter->setSpacing(10);

    auto* optStack = new QStackedWidget(footer);

    // Page 0: Page Images options
    auto* imgOptPage = new QWidget(optStack);
    auto* imgOptLayout = new QHBoxLayout(imgOptPage);
    imgOptLayout->setContentsMargins(0, 0, 0, 0);
    imgOptLayout->setSpacing(10);
    imgOptLayout->addWidget(new QLabel(trKo("이미지 형식"), imgOptPage));
    auto* imgFmtCombo = new QComboBox(imgOptPage);
    imgFmtCombo->addItem(trKo("PNG (무손실)"), QStringLiteral("png"));
    imgFmtCombo->addItem(trKo("JPEG (작은 용량)"), QStringLiteral("jpeg"));
    imgOptLayout->addWidget(imgFmtCombo);
    imgOptLayout->addSpacing(8);
    imgOptLayout->addWidget(new QLabel(trKo("해상도"), imgOptPage));
    auto* dpiCombo = new QComboBox(imgOptPage);
    dpiCombo->addItem(QStringLiteral("72 DPI"), 72);
    dpiCombo->addItem(QStringLiteral("150 DPI"), 150);
    dpiCombo->addItem(trKo("200 DPI (권장)"), 200);
    dpiCombo->addItem(trKo("300 DPI (고화질)"), 300);
    dpiCombo->addItem(trKo("원본 해상도"), 0);
    dpiCombo->setCurrentIndex(2);
    imgOptLayout->addWidget(dpiCombo);
    imgOptLayout->addStretch(1);
    optStack->addWidget(imgOptPage);

    // Page 1: Text options
    auto* txtOptPage = new QWidget(optStack);
    auto* txtOptLayout = new QHBoxLayout(txtOptPage);
    txtOptLayout->setContentsMargins(0, 0, 0, 0);
    txtOptLayout->setSpacing(10);
    txtOptLayout->addWidget(new QLabel(trKo("파일 형식"), txtOptPage));
    auto* txtFmtCombo = new QComboBox(txtOptPage);
    txtFmtCombo->addItem(trKo("텍스트 (.txt)"), QStringLiteral("txt"));
    txtFmtCombo->addItem(QStringLiteral("Markdown (.md)"), QStringLiteral("md"));
    txtOptLayout->addWidget(txtFmtCombo);
    txtOptLayout->addSpacing(8);
    auto* pageHeaderCheck = new QCheckBox(trKo("페이지 구분 머리글 포함"), txtOptPage);
    pageHeaderCheck->setChecked(true);
    txtOptLayout->addWidget(pageHeaderCheck);
    txtOptLayout->addStretch(1);
    optStack->addWidget(txtOptPage);

    // Page 2: Embedded original image extraction info
    auto* extOptPage = new QWidget(optStack);
    auto* extOptLayout = new QHBoxLayout(extOptPage);
    extOptLayout->setContentsMargins(0, 0, 0, 0);
    auto* extHint = new QLabel(trKo("선택한 페이지 안의 원본 사진·그림을 화질 손실 없이 추출합니다."), extOptPage);
    extHint->setStyleSheet(QStringLiteral("color: %1; font-size: 12px;").arg(textSub));
    extOptLayout->addWidget(extHint);
    extOptLayout->addStretch(1);
    optStack->addWidget(extOptPage);

    footerOuter->addWidget(optStack);

    auto* btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 0, 0, 0);
    btnRow->setSpacing(8);
    auto* selStatusLbl = new QLabel(footer);
    selStatusLbl->setStyleSheet(QStringLiteral("color: %1; font-size: 12px;").arg(textSub));
    auto* cancelBtn = new QPushButton(trKo("취소"), footer);
    cancelBtn->setAutoDefault(false);
    auto* exportBtn = new QPushButton(trKo("내보내기..."), footer);
    exportBtn->setProperty("accent", true);
    exportBtn->setDefault(true);
    btnRow->addWidget(selStatusLbl);
    btnRow->addStretch(1);
    btnRow->addWidget(cancelBtn);
    btnRow->addWidget(exportBtn);
    footerOuter->addLayout(btnRow);
    rootLayout->addWidget(footer);

    auto thumbToken = std::make_shared<std::atomic<int>>(1);
    QSet<int> requestedThumbs;
    auto* thumbTimer = new QTimer(&dialog);
    thumbTimer->setSingleShot(true);
    thumbTimer->setInterval(25);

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
        subtitleLbl->setText(trKo("%1 · 총 %2쪽 · %3쪽 선택됨")
                                 .arg(docFileName)
                                 .arg(pageCount)
                                 .arg(sel));
        selStatusLbl->setText(sel > 0
                                  ? trKo("선택한 %1쪽을 내보냅니다.").arg(sel)
                                  : trKo("내보낼 페이지를 선택하세요."));
        exportBtn->setText(sel > 0 ? trKo("내보내기 (%1쪽)...").arg(sel) : trKo("내보내기..."));
        exportBtn->setEnabled(sel > 0);
    };

    auto requestVisibleThumbs = [&]() {
        const int gen = thumbToken->load(std::memory_order_relaxed);
        QPointer<QListWidget> targetList(list);
        for (int p : list->visibleRowIndices()) {
            if (p < 0 || p >= pageCount || requestedThumbs.contains(p)) continue;
            requestedThumbs.insert(p);
            RasterWorkerPool::instance().enqueueRenderBgra(
                2,
                trKo("내보내기 · p.%1").arg(p + 1),
                pdfPath,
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
                                targetList->item(p)->setData(Qt::UserRole + 2, frameOrganizerThumbnail(img, darkTheme));
                                targetList->viewport()->update();
                            }
                        },
                        Qt::QueuedConnection);
                });
        }
    };

    auto applyRangeSelection = [&]() {
        const QString text = rangeEdit->text().trimmed();
        if (text.isEmpty()) return;
        const QVector<int> sel = parseSimplePageSelection(text, pageCount);
        if (sel.isEmpty()) {
            QMessageBox::warning(&dialog, trKo("내보내기"), trKo("올바른 페이지 범위를 입력하세요."));
            return;
        }
        QSet<int> wanted;
        for (int p : sel) wanted.insert(p);
        list->blockSignals(true);
        for (int i = 0; i < list->count(); ++i) {
            list->item(i)->setSelected(wanted.contains(i));
        }
        list->blockSignals(false);
        if (!sel.isEmpty()) {
            list->scrollToItem(list->item(sel.first()));
        }
        syncStatus();
    };

    optStack->setCurrentIndex(0);
    QObject::connect(modeGroup, &QButtonGroup::idToggled, &dialog, [&](int id, bool checked) {
        if (checked) optStack->setCurrentIndex(std::clamp(id, 0, 2));
    });
    QObject::connect(list, &QListWidget::itemSelectionChanged, &dialog, syncStatus);
    QObject::connect(thumbTimer, &QTimer::timeout, &dialog, requestVisibleThumbs);
    QObject::connect(list->verticalScrollBar(), &QScrollBar::valueChanged, &dialog, [&](int) {
        if (!thumbTimer->isActive()) thumbTimer->start();
    });
    list->onViewportChanged = [&]() {
        if (!thumbTimer->isActive()) thumbTimer->start();
    };

    QObject::connect(selAllAct, &QAction::triggered, &dialog, [&]() { list->selectAll(); });
    QObject::connect(selCurAct, &QAction::triggered, &dialog, [&]() {
        const int cur = std::clamp(currentPage, 0, pageCount - 1);
        list->blockSignals(true);
        for (int i = 0; i < list->count(); ++i) list->item(i)->setSelected(i == cur);
        list->blockSignals(false);
        list->scrollToItem(list->item(cur));
        syncStatus();
    });
    QObject::connect(selOddAct, &QAction::triggered, &dialog, [&]() {
        list->blockSignals(true);
        for (int i = 0; i < list->count(); ++i) list->item(i)->setSelected((i % 2) == 0);
        list->blockSignals(false);
        syncStatus();
    });
    QObject::connect(selEvenAct, &QAction::triggered, &dialog, [&]() {
        list->blockSignals(true);
        for (int i = 0; i < list->count(); ++i) list->item(i)->setSelected((i % 2) == 1);
        list->blockSignals(false);
        syncStatus();
    });
    QObject::connect(selInvertAct, &QAction::triggered, &dialog, [&]() {
        list->blockSignals(true);
        for (int i = 0; i < list->count(); ++i) list->item(i)->setSelected(!list->item(i)->isSelected());
        list->blockSignals(false);
        syncStatus();
    });
    QObject::connect(selNoneAct, &QAction::triggered, &dialog, [&]() { list->clearSelection(); });
    QObject::connect(applyRangeBtn, &QPushButton::clicked, &dialog, applyRangeSelection);
    QObject::connect(rangeEdit, &QLineEdit::returnPressed, &dialog, applyRangeSelection);

    auto* selAllShortcut = new QAction(&dialog);
    selAllShortcut->setShortcut(QKeySequence::SelectAll);
    selAllShortcut->setShortcutContext(Qt::WindowShortcut);
    QObject::connect(selAllShortcut, &QAction::triggered, &dialog, [&]() { list->selectAll(); });
    dialog.addAction(selAllShortcut);

    bool exported = false;
    QObject::connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    QObject::connect(exportBtn, &QPushButton::clicked, &dialog, [&]() {
        const auto pages = selectedPages();
        if (pages.isEmpty()) return;
        QJsonArray pagesArr;
        for (int p : pages) pagesArr.append(p);

        const int mode = modeGroup->checkedId();
        if (mode == 0) {
            const QString outDir = QFileDialog::getExistingDirectory(&dialog, trKo("이미지 저장 폴더 선택"));
            if (outDir.isEmpty()) return;
            QJsonObject reply;
            QString err;
            if (!runEditorWorkerSync(&dialog, QJsonObject{
                    {QStringLiteral("tool"), QStringLiteral("pdf_to_images")},
                    {QStringLiteral("source"), pdfPath},
                    {QStringLiteral("output_dir"), outDir},
                    {QStringLiteral("format"), imgFmtCombo->currentData().toString()},
                    {QStringLiteral("dpi"), dpiCombo->currentData().toInt()},
                    {QStringLiteral("pages"), pagesArr},
                    {QStringLiteral("stem"), docStem},
                }, &reply, &err)) {
                QMessageBox::warning(&dialog, trKo("내보내기"), err);
                return;
            }
            const int count = reply.value(QStringLiteral("files")).toArray().size();
            QMessageBox::information(&dialog, trKo("내보내기"),
                                     trKo("이미지 %1장을 저장했습니다.").arg(count));
            exported = true;
            dialog.accept();
            return;
        }
        if (mode == 1) {
            const QString fmt = txtFmtCombo->currentData().toString();
            const QString filter = (fmt == QLatin1String("md"))
                                       ? trKo("Markdown 파일 (*.md)")
                                       : trKo("텍스트 파일 (*.txt)");
            const QString srcDir = QFileInfo(pdfPath).absolutePath();
            const QString tempRoot = QDir::cleanPath(QDir::tempPath()).toLower();
            const bool inTemp = QDir::cleanPath(srcDir).toLower().startsWith(tempRoot);
            const QString baseDir = (!inTemp && QDir(srcDir).exists()) ? srcDir : QDir::homePath();
            const QString suggested = QDir(baseDir).filePath(docStem + QLatin1Char('.') + fmt);
            QString dest = QFileDialog::getSaveFileName(&dialog, trKo("텍스트 저장"), suggested, filter);
            if (dest.isEmpty()) return;
            const QString ext = QLatin1Char('.') + fmt;
            if (!dest.endsWith(ext, Qt::CaseInsensitive)) dest += ext;
            QJsonObject reply;
            QString err;
            if (!runEditorWorkerSync(&dialog, QJsonObject{
                    {QStringLiteral("tool"), QStringLiteral("export_text")},
                    {QStringLiteral("source"), pdfPath},
                    {QStringLiteral("output"), dest},
                    {QStringLiteral("format"), fmt},
                    {QStringLiteral("page_headers"), pageHeaderCheck->isChecked()},
                    {QStringLiteral("pages"), pagesArr},
                }, &reply, &err)) {
                QMessageBox::warning(&dialog, trKo("내보내기"), err);
                return;
            }
            QMessageBox::information(&dialog, trKo("내보내기"),
                                     trKo("%1쪽의 텍스트를 저장했습니다.").arg(pages.size()));
            exported = true;
            dialog.accept();
            return;
        }
        if (mode == 2) {
            const QString outDir = QFileDialog::getExistingDirectory(&dialog, trKo("원본 이미지 저장 폴더 선택"));
            if (outDir.isEmpty()) return;
            QJsonObject reply;
            QString err;
            if (!runEditorWorkerSync(&dialog, QJsonObject{
                    {QStringLiteral("tool"), QStringLiteral("extract_images")},
                    {QStringLiteral("source"), pdfPath},
                    {QStringLiteral("output_dir"), outDir},
                    {QStringLiteral("pages"), pagesArr},
                    {QStringLiteral("min_size"), 16},
                    {QStringLiteral("stem"), docStem},
                }, &reply, &err)) {
                QMessageBox::warning(&dialog, trKo("내보내기"), err);
                return;
            }
            const int count = reply.value(QStringLiteral("count")).toInt(
                reply.value(QStringLiteral("files")).toArray().size());
            if (count <= 0) {
                QMessageBox::information(&dialog, trKo("내보내기"),
                                         trKo("선택한 페이지에서 추출할 원본 이미지를 찾지 못했습니다."));
                return;
            }
            QMessageBox::information(&dialog, trKo("내보내기"),
                                     trKo("원본 이미지 %1장을 추출했습니다.").arg(count));
            exported = true;
            dialog.accept();
        }
    });

    // Populate all pages and select all by default.
    list->blockSignals(true);
    for (int i = 0; i < pageCount; ++i) {
        auto* item = new QListWidgetItem(QString::number(i + 1), list);
        item->setData(Qt::UserRole, i);
        item->setSizeHint(QSize(164, 226));
        item->setTextAlignment(Qt::AlignCenter);
    }
    list->selectAll();
    list->blockSignals(false);
    const int cur = std::clamp(currentPage, 0, pageCount - 1);
    if (auto* sm = list->selectionModel()) {
        sm->setCurrentIndex(list->model()->index(cur, 0), QItemSelectionModel::NoUpdate);
    }
    list->scrollToItem(list->item(cur));
    syncStatus();
    thumbTimer->start();
    QTimer::singleShot(0, &dialog, [&]() {
        if (selectedPages().isEmpty() && list->count() > 0) {
            list->blockSignals(true);
            list->selectAll();
            list->blockSignals(false);
            if (auto* sm = list->selectionModel()) {
                sm->setCurrentIndex(list->model()->index(cur, 0), QItemSelectionModel::NoUpdate);
            }
            syncStatus();
        }
    });

    dialog.exec();
    thumbToken->fetch_add(1, std::memory_order_relaxed);
    return exported;
}
