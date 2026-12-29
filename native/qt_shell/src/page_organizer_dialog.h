#pragma once
#include "i18n.h"

#include "fluent_icons.h"
#include "fluent_theme.h"
#include "pdf_tools_dialogs.h"
#include "raster_pool.h"

#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMetaObject>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSet>
#include <QShowEvent>
#include <QStyledItemDelegate>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>

inline bool isOrganizerImageFile(const QString& path) {
    static const QStringList kExts = {
        QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"),
        QStringLiteral("bmp"), QStringLiteral("tif"), QStringLiteral("tiff"),
        QStringLiteral("webp"), QStringLiteral("gif"),
    };
    return kExts.contains(QFileInfo(path).suffix().toLower());
}

inline bool isOrganizerInsertableFile(const QString& path) {
    return path.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive) || isOrganizerImageFile(path);
}

inline QIcon organizerReverseIcon(const QColor& color, int size = 18) {
    QPixmap pm(size * 2, size * 2);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.scale((size * 2.0) / 24.0, (size * 2.0) / 24.0);
    p.setPen(QPen(color, 1.75, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    // Left arrow (up/down swap)
    p.drawLine(QPointF(8.0, 5.0), QPointF(8.0, 19.0));
    p.drawLine(QPointF(4.8, 8.2), QPointF(8.0, 5.0));
    p.drawLine(QPointF(11.2, 8.2), QPointF(8.0, 5.0));
    p.drawLine(QPointF(16.0, 5.0), QPointF(16.0, 19.0));
    p.drawLine(QPointF(12.8, 15.8), QPointF(16.0, 19.0));
    p.drawLine(QPointF(19.2, 15.8), QPointF(16.0, 19.0));
    p.end();
    pm.setDevicePixelRatio(2.0);
    return QIcon(pm);
}

class OrganizerGridList : public QListWidget {
public:
    std::function<void()> onViewportChanged;
    std::function<void(const QStringList& paths, int insertAt)> onExternalPdfsDropped;
    std::function<void(const QVector<int>& newOrder)> onInternalReorderRequested;
    std::function<void(const QPoint& pos)> onContextMenu;

    explicit OrganizerGridList(bool darkTheme, QWidget* parent = nullptr)
        : QListWidget(parent), darkTheme_(darkTheme) {
        setAcceptDrops(true);
        setContextMenuPolicy(Qt::CustomContextMenu);
        connect(this, &QListWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
            if (onContextMenu) onContextMenu(pos);
        });
    }

    void setDarkTheme(bool dark) { darkTheme_ = dark; }

    QList<int> visibleRowIndices() const {
        QList<int> out;
        const int n = count();
        if (n == 0) return out;
        const QRect vp = viewport()->rect();
        if (vp.isEmpty()) {
            const int lim = qMin(n, 16);
            for (int i = 0; i < lim; ++i) out.append(i);
            return out;
        }
        const int stepX = qMax(1, gridSize().width() / 2);
        const int stepY = qMax(1, gridSize().height() / 2);
        int minRow = n;
        int maxRow = -1;
        for (int y = 0; y <= vp.height(); y += stepY) {
            for (int x = 0; x <= vp.width(); x += stepX) {
                const int r = indexAt(QPoint(qMin(x, vp.right()), qMin(y, vp.bottom()))).row();
                if (r >= 0) {
                    minRow = qMin(minRow, r);
                    maxRow = qMax(maxRow, r);
                }
            }
        }
        if (maxRow < 0) {
            const int lim = qMin(n, 16);
            for (int i = 0; i < lim; ++i) out.append(i);
            return out;
        }
        const int cols = qMax(1, vp.width() / qMax(1, gridSize().width()));
        const int start = qMax(0, minRow - cols);
        const int end = qMin(n - 1, maxRow + cols);
        for (int i = start; i <= end; ++i) out.append(i);
        return out;
    }

protected:
    void showEvent(QShowEvent* event) override {
        QListWidget::showEvent(event);
        if (onViewportChanged) onViewportChanged();
    }

    void resizeEvent(QResizeEvent* event) override {
        QListWidget::resizeEvent(event);
        if (onViewportChanged) onViewportChanged();
    }

    void dragEnterEvent(QDragEnterEvent* event) override {
        if (!extractInsertablePaths(event->mimeData()).isEmpty()) {
            event->acceptProposedAction();
            return;
        }
        if (event->source() == this) {
            event->acceptProposedAction();
            return;
        }
        QListWidget::dragEnterEvent(event);
    }

    void dragMoveEvent(QDragMoveEvent* event) override {
        if (!extractInsertablePaths(event->mimeData()).isEmpty() || event->source() == this) {
            dropInsertAt_ = insertionIndexAt(event->position().toPoint());
            viewport()->update();
            event->acceptProposedAction();
            return;
        }
        dropInsertAt_ = -1;
        QListWidget::dragMoveEvent(event);
    }

    void dragLeaveEvent(QDragLeaveEvent* event) override {
        dropInsertAt_ = -1;
        viewport()->update();
        QListWidget::dragLeaveEvent(event);
    }

    void dropEvent(QDropEvent* event) override {
        const QStringList paths = extractInsertablePaths(event->mimeData());
        if (!paths.isEmpty()) {
            const int at = insertionIndexAt(event->position().toPoint());
            dropInsertAt_ = -1;
            viewport()->update();
            event->acceptProposedAction();
            if (onExternalPdfsDropped) onExternalPdfsDropped(paths, at);
            return;
        }
        if (event->source() == this) {
            const int insertAt = insertionIndexAt(event->position().toPoint());
            QVector<int> moved;
            for (int r = 0; r < count(); ++r) {
                if (item(r)->isSelected()) moved.append(r);
            }
            dropInsertAt_ = -1;
            viewport()->update();
            event->setDropAction(Qt::IgnoreAction);
            event->accept();
            if (!moved.isEmpty()) {
                QSet<int> movedSet;
                int before = 0;
                for (int r : moved) {
                    movedSet.insert(r);
                    if (r < insertAt) ++before;
                }
                QVector<int> remaining;
                remaining.reserve(count() - moved.size());
                for (int r = 0; r < count(); ++r) {
                    if (!movedSet.contains(r)) remaining.append(r);
                }
                const int adjInsert = qBound(0, insertAt - before, remaining.size());
                QVector<int> newOrder;
                newOrder.reserve(count());
                for (int i = 0; i < adjInsert; ++i) newOrder.append(remaining[i]);
                for (int r : moved) newOrder.append(r);
                for (int i = adjInsert; i < remaining.size(); ++i) newOrder.append(remaining[i]);
                if (onInternalReorderRequested) {
                    QTimer::singleShot(0, this, [cb = onInternalReorderRequested, newOrder]() {
                        if (cb) cb(newOrder);
                    });
                }
            }
            return;
        }
        dropInsertAt_ = -1;
        QListWidget::dropEvent(event);
    }

    void paintEvent(QPaintEvent* event) override {
        QListWidget::paintEvent(event);
        if (dropInsertAt_ < 0 || count() == 0) return;
        const int row = qMin(dropInsertAt_, count() - 1);
        const QRect r = visualItemRect(item(row));
        const int x = (dropInsertAt_ >= count()) ? (r.right() + 3) : (r.left() - 3);
        QPainter p(viewport());
        p.setPen(QPen(darkTheme_ ? QColor("#4cc2ff") : QColor("#0f6cbd"), 3));
        p.drawLine(x, r.top() + 6, x, r.bottom() - 6);
        p.end();
    }

private:
    static QStringList extractInsertablePaths(const QMimeData* mime) {
        QStringList out;
        if (!mime || !mime->hasUrls()) return out;
        for (const QUrl& url : mime->urls()) {
            if (!url.isLocalFile()) continue;
            const QString local = url.toLocalFile();
            if (isOrganizerInsertableFile(local) && QFileInfo::exists(local)) {
                out.append(local);
            }
        }
        return out;
    }

    int insertionIndexAt(const QPoint& pos) const {
        if (auto* it = itemAt(pos)) {
            const int r = row(it);
            const QRect rect = visualItemRect(it);
            return pos.x() > rect.center().x() ? (r + 1) : r;
        }
        // Handle clicks/drops in horizontal gaps between cards in the same row.
        for (int r : visibleRowIndices()) {
            const QRect rect = visualItemRect(item(r));
            if (pos.y() >= rect.top() && pos.y() <= rect.bottom()) {
                if (pos.x() < rect.center().x()) return r;
                if (pos.x() <= rect.right() + spacing() + 12) return r + 1;
            }
        }
        return count();
    }

    bool darkTheme_ = false;
    int dropInsertAt_ = -1;
};

class OrganizerCardDelegate : public QStyledItemDelegate {
public:
    OrganizerCardDelegate(bool darkTheme, QObject* parent = nullptr)
        : QStyledItemDelegate(parent), darkTheme_(darkTheme) {}

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->setRenderHint(QPainter::SmoothPixmapTransform, true);

        const QRectF card = QRectF(option.rect).adjusted(5.0, 5.0, -5.0, -5.0);
        const bool selected = (option.state & QStyle::State_Selected) != 0;
        const bool hovered = (option.state & QStyle::State_MouseOver) != 0;

        const QColor bg = selected
                              ? (darkTheme_ ? QColor("#1e3348") : QColor("#e6f1fb"))
                              : (hovered ? (darkTheme_ ? QColor("#2e353d") : QColor("#f5f9fd"))
                                         : (darkTheme_ ? QColor("#262626") : QColor("#ffffff")));
        const QColor border = selected
                                  ? (darkTheme_ ? QColor("#4cc2ff") : QColor("#0f6cbd"))
                                  : (hovered ? (darkTheme_ ? QColor("#4d7ea8") : QColor("#9ac3e8"))
                                             : (darkTheme_ ? QColor("#383838") : QColor("#e2e2e2")));
        painter->setBrush(bg);
        painter->setPen(QPen(border, selected ? 2.0 : 1.0));
        painter->drawRoundedRect(card, 10.0, 10.0);

        const QRectF imgSlot(card.left() + 8.0, card.top() + 8.0, card.width() - 16.0, 176.0);
        const QPixmap pm = index.data(Qt::UserRole + 2).value<QPixmap>();
        if (!pm.isNull()) {
            const double px = imgSlot.left() + (imgSlot.width() - pm.width()) * 0.5;
            const double py = imgSlot.top() + (imgSlot.height() - pm.height()) * 0.5;
            painter->drawPixmap(QPointF(px, py), pm);
        }

        const QRectF labelRect(card.left() + 4.0, card.top() + 190.0, card.width() - 8.0, 24.0);
        QFont f = option.font;
        f.setPointSizeF(9.5);
        f.setBold(selected);
        painter->setFont(f);
        painter->setPen(darkTheme_ ? QColor("#f2f2f2") : QColor("#1f1f1f"));
        painter->drawText(labelRect, Qt::AlignHCenter | Qt::AlignVCenter,
                          index.data(Qt::DisplayRole).toString());

        painter->restore();
    }

    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override {
        return QSize(164, 226);
    }

private:
    bool darkTheme_ = false;
};

inline QPixmap frameOrganizerThumbnail(const QImage& raw, bool darkTheme) {
    if (raw.isNull()) return {};
    constexpr int kBoxW = 136;
    constexpr int kBoxH = 172;
    constexpr int kPad = 4;
    const QImage scaled = raw.scaled(
        kBoxW - kPad * 2, kBoxH - kPad * 2,
        Qt::KeepAspectRatio, Qt::SmoothTransformation);
    QPixmap canvas(scaled.width() + 4, scaled.height() + 5);
    canvas.fill(Qt::transparent);
    QPainter p(&canvas);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    p.setPen(Qt::NoPen);
    p.setBrush(darkTheme ? QColor(0, 0, 0, 110) : QColor(0, 0, 0, 28));
    p.drawRoundedRect(QRect(2, 3, scaled.width(), scaled.height()), 3, 3);
    p.fillRect(QRect(1, 1, scaled.width(), scaled.height()), Qt::white);
    p.drawImage(1, 1, scaled);
    p.setPen(QPen(darkTheme ? QColor(255, 255, 255, 36) : QColor(0, 0, 0, 32), 1));
    p.setBrush(Qt::NoBrush);
    p.drawRect(QRect(1, 1, scaled.width() - 1, scaled.height() - 1));
    return canvas;
}

inline bool showPageOrganizerDialog(
    QWidget* parent,
    const QString& pdfPath,
    int initialPageCount,
    bool darkTheme = false,
    const std::function<void()>& onSavedInPlace = nullptr,
    const QString& displayFileName = QString(),
    bool inPlaceFileSave = true) {
    if (pdfPath.isEmpty() || initialPageCount <= 0) return false;

    const QString docFileName = displayFileName.isEmpty() ? QFileInfo(pdfPath).fileName() : displayFileName;

    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        QMessageBox::warning(parent, trKo("페이지 구성기"), trKo("임시 폴더를 만들 수 없습니다."));
        return false;
    }
    const QString sourceCopy = tmp.filePath(QStringLiteral("source.pdf"));
    if (!QFile::copy(pdfPath, sourceCopy)) {
        QMessageBox::warning(parent, trKo("페이지 구성기"), trKo("작업 복사본을 만들 수 없습니다."));
        return false;
    }
    PdfBridge::instance().propagatePassword(pdfPath, sourceCopy);

    QDialog dialog(parent);
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    dialog.setWindowTitle(trKo("페이지 구성기 · ") + docFileName);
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
            min-width: 32px;
            max-width: 32px;
            min-height: 28px;
            max-height: 28px;
            padding: 0;
            color: %7;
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
    auto* titleLbl = new QLabel(trKo("페이지 구성기"), header);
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

    auto makeBtn = [&](const QIcon& icon, const QString& label, const QString& tip) {
        auto* btn = new QToolButton(bar);
        btn->setObjectName(QStringLiteral("organizerBtn"));
        btn->setToolButtonStyle(Qt::ToolButtonIconOnly);
        btn->setIcon(icon);
        btn->setIconSize(QSize(18, 18));
        btn->setAccessibleName(label);
        btn->setToolTip(label + QStringLiteral(" — ") + tip);
        barLayout->addWidget(btn);
        return btn;
    };
    auto makeNamedBtn = [&](const QString& iconName, const QString& label, const QString& tip) {
        return makeBtn(fluentIcon(iconName, iconColor, 18), label, tip);
    };
    auto addSep = [&]() {
        auto* sep = new QFrame(bar);
        sep->setObjectName(QStringLiteral("organizerSep"));
        sep->setFixedHeight(20);
        barLayout->addWidget(sep);
    };

    auto* rotLeftBtn = makeNamedBtn(QStringLiteral("rotate_ccw"), trKo("왼쪽 회전"), trKo("선택한 페이지를 반시계 방향으로 90° 회전"));
    auto* rotRightBtn = makeNamedBtn(QStringLiteral("rotate_cw"), trKo("오른쪽 회전"), trKo("선택한 페이지를 시계 방향으로 90° 회전"));
    addSep();
    auto* addPageBtn = makeNamedBtn(QStringLiteral("plus"), trKo("페이지 추가"), trKo("파일(PDF / 이미지) 또는 빈 페이지 추가"));
    addPageBtn->setPopupMode(QToolButton::InstantPopup);
    auto* addPageMenu = new QMenu(addPageBtn);
    auto* addFromFileAct = addPageMenu->addAction(fluentIcon(QStringLiteral("open"), iconColor, 16), trKo("파일에서 추가 (PDF / 이미지)..."));
    auto* addBlankAct = addPageMenu->addAction(fluentIcon(QStringLiteral("plus"), iconColor, 16), trKo("빈 페이지 추가"));
    addPageBtn->setMenu(addPageMenu);
    auto* dupBtn = makeNamedBtn(QStringLiteral("pages"), trKo("선택 복제"), trKo("선택한 페이지를 바로 뒤에 복제 (Ctrl+D)"));
    auto* reverseBtn = makeBtn(organizerReverseIcon(iconColor, 18), trKo("순서 뒤집기"), trKo("2쪽 이상 선택 시 선택 영역만, 아니면 전체 순서를 뒤집기"));
    auto* insertBtn = makeNamedBtn(QStringLiteral("open"), trKo("파일 삽입 (PDF / 이미지)..."), trKo("다른 PDF 또는 이미지 파일을 순서대로 삽입"));
    auto* extractBtn = makeNamedBtn(QStringLiteral("download"), trKo("선택 추출..."), trKo("선택한 페이지들을 새 PDF 파일로 저장"));
    auto* splitBtn = makeNamedBtn(QStringLiteral("copy"), trKo("범위 분할..."), trKo("페이지 범위를 지정해 여러 PDF 파일로 분할"));
    auto* deleteBtn = makeNamedBtn(QStringLiteral("delete"), trKo("삭제"), trKo("선택한 페이지 삭제 (Delete)"));
    addSep();
    auto* selectBtn = makeNamedBtn(QStringLiteral("select_all"), trKo("선택"), trKo("페이지 선택 도구"));
    selectBtn->setPopupMode(QToolButton::InstantPopup);
    auto* selectMenu = new QMenu(selectBtn);
    auto* selAllAct = selectMenu->addAction(trKo("전체 선택 (Ctrl+A)"));
    auto* selOddAct = selectMenu->addAction(trKo("홀수 쪽 선택"));
    auto* selEvenAct = selectMenu->addAction(trKo("짝수 쪽 선택"));
    auto* selInvertAct = selectMenu->addAction(trKo("선택 반전"));
    selectMenu->addSeparator();
    auto* selNoneAct = selectMenu->addAction(trKo("선택 해제"));
    selectBtn->setMenu(selectMenu);

    barLayout->addStretch(1);
    auto* undoBtn = makeNamedBtn(QStringLiteral("undo"), trKo("실행 취소"), trKo("이전 작업 취소 (Ctrl+Z)"));
    auto* redoBtn = makeNamedBtn(QStringLiteral("redo"), trKo("다시 실행"), trKo("취소한 작업 다시 실행 (Ctrl+Y)"));
    rootLayout->addWidget(bar);

    // 3. Thumbnail grid (lazy visible rendering + external PDF drag-drop)
    auto* list = new OrganizerGridList(darkTheme, &dialog);
    list->setObjectName(QStringLiteral("organizerGrid"));
    list->setViewMode(QListView::IconMode);
    list->setGridSize(QSize(172, 234));
    list->setResizeMode(QListView::Adjust);
    list->setMovement(QListView::Snap);
    list->setDragDropMode(QAbstractItemView::InternalMove);
    list->setSelectionMode(QAbstractItemView::ExtendedSelection);
    list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    list->setMouseTracking(true);
    list->setSpacing(6);
    list->setUniformItemSizes(true);
    list->setItemDelegate(new OrganizerCardDelegate(darkTheme, list));
    rootLayout->addWidget(list, 1);

    // 4. Footer
    auto* footer = new QFrame(&dialog);
    footer->setObjectName(QStringLiteral("organizerFooter"));
    auto* footerLayout = new QHBoxLayout(footer);
    footerLayout->setContentsMargins(20, 10, 20, 12);
    footerLayout->setSpacing(8);
    auto* dirtyLbl = new QLabel(footer);
    dirtyLbl->setStyleSheet(QStringLiteral("color: %1; font-size: 12px;").arg(textSub));
    auto* cancelBtn = new QPushButton(trKo("취소"), footer);
    auto* applyBtn = new QPushButton(
        inPlaceFileSave ? trKo("저장 (적용)") : trKo("적용"), footer);
    applyBtn->setProperty("accent", true);
    applyBtn->setDefault(true);
    footerLayout->addWidget(dirtyLbl);
    footerLayout->addStretch(1);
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
        const QString selText = sel > 0
                                    ? trKo(" · %1쪽 선택됨").arg(sel)
                                    : QString();
        subtitleLbl->setText(trKo("%1 · 총 %2쪽%3 · 드래그로 순서 변경 · 외부 PDF·이미지 끌어 놓아 삽입")
                                 .arg(docFileName)
                                 .arg(currentPageCount)
                                 .arg(selText));
        rotLeftBtn->setEnabled(sel > 0);
        rotRightBtn->setEnabled(sel > 0);
        dupBtn->setEnabled(sel > 0);
        reverseBtn->setEnabled(currentPageCount >= 2);
        extractBtn->setEnabled(sel > 0);
        deleteBtn->setEnabled(sel > 0 && sel < currentPageCount);
        undoBtn->setEnabled(cursor > 0);
        redoBtn->setEnabled(cursor < history.size());
        dirtyLbl->setText(cursor > 0
                              ? trKo("미저장 변경 %1건").arg(cursor)
                              : trKo("변경 사항 없음"));
    };

    auto prefixOps = [&](int n) {
        QJsonArray out;
        for (int i = 0; i < n && i < history.size(); ++i) out.append(history.at(i));
        return out;
    };

    auto requestVisibleThumbs = [&]() {
        const int gen = thumbToken->load(std::memory_order_relaxed);
        QPointer<QListWidget> targetList(list);
        const QString pdfForThumbs = currentPdf;
        for (int p : list->visibleRowIndices()) {
            if (p < 0 || p >= currentPageCount || requestedThumbs.contains(p)) continue;
            requestedThumbs.insert(p);
            RasterWorkerPool::instance().enqueueRenderBgra(
                2,
                trKo("구성기 · p.%1").arg(p + 1),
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
                                targetList->item(p)->setData(Qt::UserRole + 2, frameOrganizerThumbnail(img, darkTheme));
                                targetList->viewport()->update();
                            }
                        },
                        Qt::QueuedConnection);
                });
        }
    };

    auto reloadThumbs = [&]() {
        thumbToken->fetch_add(1, std::memory_order_relaxed);
        requestedThumbs.clear();
        list->blockSignals(true);
        list->clear();
        for (int p = 0; p < currentPageCount; ++p) {
            auto* item = new QListWidgetItem(QString::number(p + 1), list);
            item->setData(Qt::UserRole, p);
            item->setSizeHint(QSize(164, 226));
        }
        list->blockSignals(false);
        syncStatus();
        thumbTimer->start();
    };

    auto applyOps = [&](const QJsonArray& ops, bool append) {
        const QString output = tmp.filePath(QStringLiteral("rev_%1.pdf").arg(++revision));
        QJsonObject reply;
        QString err;
        const QJsonObject req{
            {QStringLiteral("source"), sourceCopy},
            {QStringLiteral("output"), output},
            {QStringLiteral("operations"), ops},
            {QStringLiteral("preserve_xrefs"), true},
        };
        if (!runEditorWorkerSync(&dialog, req, &reply, &err)) {
            QMessageBox::warning(&dialog, trKo("페이지 구성기"), err);
            return false;
        }
        PdfBridge::instance().propagatePassword(pdfPath, output);
        currentPdf = output;
        currentPageCount = reply.value(QStringLiteral("pages")).toInt(currentPageCount);
        if (append) history = ops;
        cursor = static_cast<int>(ops.size());
        reloadThumbs();
        return true;
    };

    auto doInsertFilesAt = [&](const QStringList& files, int insertAt) {
        int at = qBound(0, insertAt, currentPageCount);
        auto flushImageBatch = [&](QStringList& imgBatch) -> bool {
            if (imgBatch.isEmpty()) return true;
            QJsonArray imgArr;
            for (const QString& imgPath : imgBatch) imgArr.append(imgPath);
            imgBatch.clear();
            const QString tmpImgPdf = tmp.filePath(QStringLiteral("ins_img_%1.pdf").arg(++revision));
            QJsonObject imgReply;
            QString imgErr;
            if (!runEditorWorkerSync(&dialog, QJsonObject{
                    {QStringLiteral("tool"), QStringLiteral("images_to_pdf")},
                    {QStringLiteral("files"), imgArr},
                    {QStringLiteral("output"), tmpImgPdf},
                }, &imgReply, &imgErr)) {
                QMessageBox::warning(&dialog, trKo("페이지 구성기"), imgErr);
                return false;
            }
            const int before = currentPageCount;
            QJsonArray next = prefixOps(cursor);
            next.append(QJsonObject{
                {QStringLiteral("action"), QStringLiteral("insert_pdf")},
                {QStringLiteral("at"), at},
                {QStringLiteral("file"), tmpImgPdf},
            });
            if (!applyOps(next, true)) return false;
            const int added = currentPageCount - before;
            if (added > 0) at += added;
            return true;
        };

        QStringList pendingImages;
        for (const QString& file : files) {
            if (isOrganizerImageFile(file)) {
                pendingImages.append(file);
                continue;
            }
            if (!flushImageBatch(pendingImages)) return;
            const QString copy = tmp.filePath(QStringLiteral("ins_%1.pdf").arg(++revision));
            if (!QFile::copy(file, copy)) continue;
            PdfBridge::instance().propagatePassword(file, copy);
            const int before = currentPageCount;
            QJsonArray next = prefixOps(cursor);
            QJsonObject insOp{
                {QStringLiteral("action"), QStringLiteral("insert_pdf")},
                {QStringLiteral("at"), at},
                {QStringLiteral("file"), copy},
            };
            const QString filePw = PdfBridge::instance().passwordFor(file);
            if (!filePw.isEmpty()) insOp.insert(QStringLiteral("password"), filePw);
            next.append(insOp);
            if (!applyOps(next, true)) return;
            const int added = currentPageCount - before;
            if (added > 0) at += added;
        }
        flushImageBatch(pendingImages);
    };

    auto doRotate = [&](int deg) {
        const auto pages = selectedPages();
        if (pages.isEmpty()) return;
        QJsonArray arr;
        for (int p : pages) arr.append(p);
        QJsonArray next = prefixOps(cursor);
        next.append(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("rotate_pages")},
            {QStringLiteral("pages"), arr},
            {QStringLiteral("degrees"), deg},
        });
        applyOps(next, true);
    };

    auto doBlank = [&]() {
        const auto pages = selectedPages();
        const int at = pages.isEmpty() ? currentPageCount : (pages.last() + 1);
        QJsonArray next = prefixOps(cursor);
        next.append(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("insert_blank")},
            {QStringLiteral("at"), at},
        });
        applyOps(next, true);
    };

    auto doDuplicate = [&]() {
        const auto pages = selectedPages();
        if (pages.isEmpty()) return;
        QJsonArray arr;
        for (int p : pages) arr.append(p);
        QJsonArray next = prefixOps(cursor);
        next.append(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("duplicate_pages")},
            {QStringLiteral("pages"), arr},
        });
        applyOps(next, true);
    };

    auto doReverse = [&]() {
        if (currentPageCount < 2) return;
        const auto pages = selectedPages();
        QList<int> order;
        order.reserve(currentPageCount);
        for (int i = 0; i < currentPageCount; ++i) order.append(i);
        if (pages.size() >= 2) {
            for (int i = 0; i < pages.size(); ++i) {
                order[pages[i]] = pages[pages.size() - 1 - i];
            }
        } else {
            std::reverse(order.begin(), order.end());
        }
        QJsonArray arr;
        for (int p : order) arr.append(p);
        QJsonArray next = prefixOps(cursor);
        next.append(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("reorder_pages")},
            {QStringLiteral("order"), arr},
        });
        applyOps(next, true);
    };

    auto doInsertDialog = [&]() {
        const QStringList files = QFileDialog::getOpenFileNames(
            &dialog,
            trKo("추가할 파일 선택 (PDF / 이미지)"),
            QString(),
            trKo("PDF 및 이미지 (*.pdf *.png *.jpg *.jpeg *.bmp *.tif *.tiff *.webp *.gif);;PDF 파일 (*.pdf);;이미지 파일 (*.png *.jpg *.jpeg *.bmp *.tif *.tiff *.webp *.gif)"));
        if (files.isEmpty()) return;
        const auto pages = selectedPages();
        const int at = pages.isEmpty() ? currentPageCount : (pages.last() + 1);
        doInsertFilesAt(files, at);
    };

    auto doExtract = [&]() {
        const auto pages = selectedPages();
        if (pages.isEmpty()) return;
        QString dest = QFileDialog::getSaveFileName(
            &dialog, trKo("선택 페이지 추출"), QString(), trKo("PDF 파일 (*.pdf)"));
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
            QMessageBox::warning(&dialog, trKo("페이지 구성기"), err);
            return;
        }
        QMessageBox::information(&dialog, trKo("페이지 구성기"),
                                 trKo("%1쪽을 추출했습니다.").arg(pages.size()));
    };

    auto doDelete = [&]() {
        const auto pages = selectedPages();
        if (pages.isEmpty()) return;
        if (pages.size() >= currentPageCount) {
            QMessageBox::warning(&dialog, trKo("페이지 구성기"), trKo("마지막 페이지는 삭제할 수 없습니다."));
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
    };

    auto doUndo = [&]() {
        if (cursor > 0) applyOps(prefixOps(cursor - 1), false);
    };
    auto doRedo = [&]() {
        if (cursor < history.size()) applyOps(prefixOps(cursor + 1), false);
    };
    auto doApplySave = [&]() {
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
            QMessageBox::warning(&dialog, trKo("페이지 구성기"), err);
            return;
        }
        modifiedSaved = true;
        if (onSavedInPlace) onSavedInPlace();
        dialog.accept();
    };

    QObject::connect(thumbTimer, &QTimer::timeout, &dialog, requestVisibleThumbs);
    QObject::connect(list->verticalScrollBar(), &QScrollBar::valueChanged, &dialog, [&](int) {
        if (!thumbTimer->isActive()) thumbTimer->start();
    });
    list->onViewportChanged = [&]() {
        if (!thumbTimer->isActive()) thumbTimer->start();
    };
    list->onExternalPdfsDropped = [&](const QStringList& paths, int insertAt) {
        doInsertFilesAt(paths, insertAt);
    };
    list->onContextMenu = [&](const QPoint& pos) {
        if (auto* it = list->itemAt(pos)) {
            if (!it->isSelected()) {
                list->clearSelection();
                it->setSelected(true);
                list->setCurrentItem(it);
            }
        }
        const auto pages = selectedPages();
        const bool hasSel = !pages.isEmpty();
        QMenu menu(&dialog);
        auto* aL = menu.addAction(fluentIcon(QStringLiteral("rotate_ccw"), iconColor, 16), trKo("왼쪽 회전"));
        auto* aR = menu.addAction(fluentIcon(QStringLiteral("rotate_cw"), iconColor, 16), trKo("오른쪽 회전"));
        aL->setEnabled(hasSel);
        aR->setEnabled(hasSel);
        menu.addSeparator();
        auto* aDup = menu.addAction(fluentIcon(QStringLiteral("pages"), iconColor, 16), trKo("선택 복제"));
        aDup->setEnabled(hasSel);
        auto* aRev = menu.addAction(organizerReverseIcon(iconColor, 16), trKo("순서 뒤집기"));
        aRev->setEnabled(currentPageCount >= 2);
        auto* aBlank = menu.addAction(fluentIcon(QStringLiteral("plus"), iconColor, 16), trKo("빈 페이지 추가"));
        auto* aIns = menu.addAction(fluentIcon(QStringLiteral("open"), iconColor, 16), trKo("파일에서 추가 (PDF / 이미지)..."));
        auto* aExt = menu.addAction(fluentIcon(QStringLiteral("download"), iconColor, 16), trKo("선택 추출..."));
        aExt->setEnabled(hasSel);
        menu.addSeparator();
        auto* aDel = menu.addAction(fluentIcon(QStringLiteral("delete"), darkTheme ? QColor("#ff99a4") : QColor("#c42b1c"), 16), trKo("삭제"));
        aDel->setEnabled(hasSel && pages.size() < currentPageCount);
        QObject::connect(aL, &QAction::triggered, &dialog, [&]() { doRotate(-90); });
        QObject::connect(aR, &QAction::triggered, &dialog, [&]() { doRotate(90); });
        QObject::connect(aDup, &QAction::triggered, &dialog, doDuplicate);
        QObject::connect(aRev, &QAction::triggered, &dialog, doReverse);
        QObject::connect(aBlank, &QAction::triggered, &dialog, doBlank);
        QObject::connect(aIns, &QAction::triggered, &dialog, doInsertDialog);
        QObject::connect(aExt, &QAction::triggered, &dialog, doExtract);
        QObject::connect(aDel, &QAction::triggered, &dialog, doDelete);
        menu.exec(list->viewport()->mapToGlobal(pos));
    };

    QObject::connect(list, &QListWidget::itemSelectionChanged, &dialog, syncStatus);
    list->onInternalReorderRequested = [&](const QVector<int>& newOrder) {
        QJsonArray order;
        bool changed = false;
        for (int i = 0; i < newOrder.size(); ++i) {
            order.append(newOrder[i]);
            if (newOrder[i] != i) changed = true;
        }
        if (!changed || newOrder.size() != currentPageCount) return;
        QJsonArray next = prefixOps(cursor);
        next.append(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("reorder_pages")},
            {QStringLiteral("order"), order},
        });
        applyOps(next, true);
    };

    QObject::connect(rotLeftBtn, &QToolButton::clicked, &dialog, [&]() { doRotate(-90); });
    QObject::connect(rotRightBtn, &QToolButton::clicked, &dialog, [&]() { doRotate(90); });
    QObject::connect(addFromFileAct, &QAction::triggered, &dialog, doInsertDialog);
    QObject::connect(addBlankAct, &QAction::triggered, &dialog, doBlank);
    QObject::connect(dupBtn, &QToolButton::clicked, &dialog, doDuplicate);
    QObject::connect(reverseBtn, &QToolButton::clicked, &dialog, doReverse);
    QObject::connect(insertBtn, &QToolButton::clicked, &dialog, doInsertDialog);
    QObject::connect(extractBtn, &QToolButton::clicked, &dialog, doExtract);
    QObject::connect(splitBtn, &QToolButton::clicked, &dialog, [&]() {
        showSplitPdfDialog(&dialog, currentPdf, currentPageCount);
    });
    QObject::connect(deleteBtn, &QToolButton::clicked, &dialog, doDelete);
    QObject::connect(undoBtn, &QToolButton::clicked, &dialog, doUndo);
    QObject::connect(redoBtn, &QToolButton::clicked, &dialog, doRedo);

    QObject::connect(selAllAct, &QAction::triggered, &dialog, [&]() { list->selectAll(); });
    QObject::connect(selNoneAct, &QAction::triggered, &dialog, [&]() { list->clearSelection(); });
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

    auto addShortcut = [&](const QKeySequence& seq, const std::function<void()>& fn) {
        auto* act = new QAction(&dialog);
        act->setShortcut(seq);
        act->setShortcutContext(Qt::WindowShortcut);
        QObject::connect(act, &QAction::triggered, &dialog, fn);
        dialog.addAction(act);
    };
    addShortcut(QKeySequence::Delete, doDelete);
    addShortcut(QKeySequence::Undo, doUndo);
    addShortcut(QKeySequence::Redo, doRedo);
    addShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z), doRedo);
    addShortcut(QKeySequence::SelectAll, [&]() { list->selectAll(); });
    addShortcut(QKeySequence(Qt::CTRL | Qt::Key_D), doDuplicate);
    addShortcut(QKeySequence::Save, doApplySave);

    auto confirmDiscardClose = [&]() -> bool {
        if (modifiedSaved || cursor == 0) return true;
        return QMessageBox::question(
                   &dialog,
                   trKo("페이지 구성기"),
                   trKo("저장하지 않은 변경 사항이 있습니다.\n변경 사항을 버리고 닫을까요?"),
                   QMessageBox::Yes | QMessageBox::No,
                   QMessageBox::No) == QMessageBox::Yes;
    };
    struct CloseGuard : public QObject {
        std::function<bool()> allowClose;
        explicit CloseGuard(QObject* p, std::function<bool()> fn) : QObject(p), allowClose(std::move(fn)) {}
        bool eventFilter(QObject*, QEvent* ev) override {
            if (ev->type() == QEvent::Close && allowClose && !allowClose()) {
                ev->ignore();
                return true;
            }
            return false;
        }
    };
    dialog.installEventFilter(new CloseGuard(&dialog, confirmDiscardClose));
    QObject::connect(cancelBtn, &QPushButton::clicked, &dialog, [&]() {
        if (confirmDiscardClose()) {
            dialog.reject();
        }
    });
    QObject::connect(applyBtn, &QPushButton::clicked, &dialog, doApplySave);

    reloadThumbs();
    dialog.exec();
    thumbToken->fetch_add(1, std::memory_order_relaxed);
    return modifiedSaved;
}
