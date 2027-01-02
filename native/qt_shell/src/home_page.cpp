#include "home_page.h"

#include "fluent_icons.h"
#include "fluent_theme.h"
#include "i18n.h"
#include "pdf_bridge.h"
#include "power_mode.h"
#include "raster_pool.h"
#include "settings_store.h"

#include <QApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QRect>
#include <QRectF>
#include <QResizeEvent>
#include <QSaveFile>
#include <QThreadPool>

#ifndef LEAFLET_APP_VERSION
#define LEAFLET_APP_VERSION "1.45.2"
#endif
#include <QScrollArea>
#include <QScrollBar>
#include <QShowEvent>
#include <QSize>
#include <QSizePolicy>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>

namespace {

constexpr int kPreviewHeight = 116;
constexpr int kCellHeight = 198;
constexpr int kMinCellWidth = 196;

QRect homeCardStarHitRect(const QRect& itemRect) {
    const QRect card = itemRect.adjusted(9, 9, -9, -9);
    QRect preview = card.adjusted(9, 8, -9, 0);
    preview.setHeight(kPreviewHeight);
    return QRect(preview.right() - 24, preview.top() + 2, 22, 22);
}

bool isHwpFile(const QString& path) {
    return path.endsWith(QStringLiteral(".hwp"), Qt::CaseInsensitive);
}

bool isHwpxFile(const QString& path) {
    return path.endsWith(QStringLiteral(".hwpx"), Qt::CaseInsensitive);
}

bool isEpubFile(const QString& path) {
    return path.endsWith(QStringLiteral(".epub"), Qt::CaseInsensitive);
}

bool isHancomFile(const QString& path) {
    return isHwpFile(path) || isHwpxFile(path);
}

class PreviewCardDelegate : public QStyledItemDelegate {
public:
    explicit PreviewCardDelegate(HomePage* home, QObject* parent = nullptr)
        : QStyledItemDelegate(parent)
        , home_(home) {
        const QString hwpxIco = findAssetPath(QStringLiteral("assets/leaflet_hwpx.ico"));
        if (!hwpxIco.isEmpty()) {
            hwpxIcon_ = QIcon(hwpxIco);
        }
        const QString hwpIco = findAssetPath(QStringLiteral("assets/leaflet_hwp.ico"));
        hwpIcon_ = hwpIco.isEmpty() ? hwpxIcon_ : QIcon(hwpIco);
        const QString epubIco = findAssetPath(QStringLiteral("assets/leaflet_epub.ico"));
        if (!epubIco.isEmpty()) {
            epubIcon_ = QIcon(epubIco);
        }
        favStarLight_ = fluentIcon(QStringLiteral("star_filled"), QColor(QStringLiteral("#0f6cbd")), 16);
        outlineStarLight_ = fluentIcon(QStringLiteral("star"), QColor(QStringLiteral("#7a7a7a")), 16);
        favStarDark_ = fluentIcon(QStringLiteral("star_filled"), QColor(QStringLiteral("#60b4ff")), 16);
        outlineStarDark_ = fluentIcon(QStringLiteral("star"), QColor(QStringLiteral("#d0d5dd")), 16);
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        const QString path = index.data(Qt::UserRole).toString();
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->setRenderHint(QPainter::SmoothPixmapTransform, true);
        const QPalette palette = QApplication::palette();

        if (path.isEmpty()) {
            painter->setPen(palette.color(QPalette::Disabled, QPalette::Text));
            painter->drawText(option.rect.adjusted(12, 0, -12, 0),
                              Qt::AlignVCenter | Qt::TextWordWrap,
                              index.data(Qt::DisplayRole).toString());
            painter->restore();
            return;
        }

        const bool selected = (option.state & QStyle::State_Selected) != 0;
        const bool hovered = (option.state & QStyle::State_MouseOver) != 0;
        const QRect card = option.rect.adjusted(9, 9, -9, -9);

        painter->setPen(QPen(palette.color(selected ? QPalette::Highlight : QPalette::Mid), 1));
        QColor bg = palette.color(QPalette::Base);
        if (selected || hovered) {
            bg = palette.color(QPalette::Highlight);
            bg.setAlpha(selected ? 35 : 18);
        }
        painter->setBrush(bg);
        painter->drawRoundedRect(QRectF(card), 8.0, 8.0);

        QRect preview = card.adjusted(9, 8, -9, 0);
        preview.setHeight(kPreviewHeight);
        painter->setPen(Qt::NoPen);
        painter->setBrush(palette.color(QPalette::AlternateBase));
        painter->drawRoundedRect(QRectF(preview), 4.0, 4.0);

        const HomePage::PreviewEntry entry = home_ ? home_->lookupPreview(path) : HomePage::PreviewEntry{};
        if (entry.status == HomePage::PreviewStatus::Ready && !entry.image.isNull()) {
            const QSize avail = preview.size() - QSize(8, 8);
            const QSize scaled = entry.image.size().scaled(avail, Qt::KeepAspectRatio);
            const QRect target(
                preview.center().x() - scaled.width() / 2,
                preview.center().y() - scaled.height() / 2,
                scaled.width(),
                scaled.height()
            );
            painter->drawImage(target, entry.image);
            painter->setPen(QPen(palette.color(QPalette::Mid), 1));
            painter->setBrush(Qt::NoBrush);
            painter->drawRect(target);
        } else if (isHancomFile(path) && !(isHwpFile(path) ? hwpIcon_ : hwpxIcon_).isNull()) {
            constexpr int iconSize = 64;
            (isHwpFile(path) ? hwpIcon_ : hwpxIcon_).paint(painter, QRect(
                preview.center().x() - iconSize / 2,
                preview.center().y() - iconSize / 2,
                iconSize,
                iconSize
            ));
        } else if (isEpubFile(path) && !epubIcon_.isNull()) {
            constexpr int iconSize = 64;
            epubIcon_.paint(painter, QRect(
                preview.center().x() - iconSize / 2,
                preview.center().y() - iconSize / 2,
                iconSize,
                iconSize
            ));
        } else {
            const QRect paper(preview.center().x() - 19, preview.top() + 17, 38, 49);
            painter->setPen(QPen(palette.color(QPalette::Mid), 1));
            painter->setBrush(palette.color(QPalette::Base));
            painter->drawRoundedRect(QRectF(paper), 2.0, 2.0);
            painter->setPen(palette.color(QPalette::Text));
            painter->drawText(paper, Qt::AlignCenter,
                              isHwpFile(path)
                                  ? QStringLiteral("HWP")
                                  : (isHwpxFile(path)
                                         ? QStringLiteral("HWPX")
                                         : (isEpubFile(path) ? QStringLiteral("EPUB") : QStringLiteral("PDF"))));
            painter->setPen(palette.color(QPalette::Disabled, QPalette::Text));
            QString statusText = trKo("미리보기 준비 중…");
            if (entry.status == HomePage::PreviewStatus::Missing) {
                statusText = trKo("파일 없음");
            } else if (entry.status == HomePage::PreviewStatus::Unavailable) {
                statusText = trKo("미리보기 없음");
            }
            painter->drawText(preview.adjusted(0, 75, 0, 0), Qt::AlignCenter, statusText);
        }

        const bool isFav = home_ && home_->isFavoritePath(path);
        if (isFav || hovered) {
            const bool dark = palette.color(QPalette::Window).lightness() < 128;
            const QRect hit = homeCardStarHitRect(option.rect);
            if (hovered) {
                painter->setPen(Qt::NoPen);
                QColor pill = dark ? QColor(QStringLiteral("#2d333b")) : palette.color(QPalette::Base);
                pill.setAlpha(dark ? 230 : 210);
                painter->setBrush(pill);
                painter->drawRoundedRect(QRectF(hit), 5.0, 5.0);
            }
            const QRect iconRect(hit.center().x() - 8, hit.center().y() - 8, 16, 16);
            const QIcon& starIcon = isFav
                                        ? (dark ? favStarDark_ : favStarLight_)
                                        : (dark ? outlineStarDark_ : outlineStarLight_);
            starIcon.paint(painter, iconRect);
        }

        const QRect titleRect(card.left() + 10, preview.bottom() + 8, card.width() - 20, 20);
        const QFileInfo fi(path);
        QFont font = option.font;
        font.setBold(true);
        painter->setFont(font);
        painter->setPen(palette.color(QPalette::Text));
        const QFontMetrics fmTitle(font);
        painter->drawText(titleRect, Qt::AlignVCenter,
                          fmTitle.elidedText(fi.fileName(), Qt::ElideMiddle, titleRect.width()));

        font.setBold(false);
        font.setPointSizeF(std::max(8.0, font.pointSizeF() - 1.0));
        painter->setFont(font);
        painter->setPen(palette.color(QPalette::Disabled, QPalette::Text));
        const QFontMetrics fmDir(font);
        painter->drawText(titleRect.translated(0, 20), Qt::AlignVCenter,
                          fmDir.elidedText(QDir::toNativeSeparators(fi.path()),
                                           Qt::ElideMiddle, titleRect.width()));

        if (option.state & QStyle::State_HasFocus) {
            painter->setBrush(Qt::NoBrush);
            painter->setPen(QPen(palette.color(QPalette::Highlight), 2, Qt::DotLine));
            painter->drawRoundedRect(QRectF(card.adjusted(2, 2, -2, -2)), 7.0, 7.0);
        }

        painter->restore();
    }

private:
    HomePage* home_ = nullptr;
    QIcon hwpIcon_;
    QIcon hwpxIcon_;
    QIcon epubIcon_;
    QIcon favStarLight_;
    QIcon outlineStarLight_;
    QIcon favStarDark_;
    QIcon outlineStarDark_;
};

} // namespace

class HomeCardList : public QListWidget {
    Q_OBJECT
public:
    HomeCardList(QString emptyText, HomePage* home, QWidget* parent = nullptr)
        : QListWidget(parent)
        , home_(home)
        , emptyText_(std::move(emptyText)) {
        setObjectName(QStringLiteral("startFileList"));
        setViewMode(QListView::IconMode);
        setResizeMode(QListView::Adjust);
        setMovement(QListView::Static);
        setWrapping(true);
        setSpacing(0);
        setUniformItemSizes(true);
        setSelectionMode(QAbstractItemView::SingleSelection);
        setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        setMouseTracking(true);
        setItemDelegate(new PreviewCardDelegate(home, this));
        setMinimumHeight(56);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setContextMenuPolicy(Qt::CustomContextMenu);

        connect(this, &QListWidget::itemClicked, this, [this](QListWidgetItem* it) {
            if (!it) return;
            const QString p = it->data(Qt::UserRole).toString();
            if (!p.isEmpty()) emit openRequested(p);
        });
        connect(this, &QListWidget::itemActivated, this, [this](QListWidgetItem* it) {
            if (!it) return;
            const QString p = it->data(Qt::UserRole).toString();
            if (!p.isEmpty()) emit openRequested(p);
        });
    }

    int columns() const { return columns_; }
    void setReorderable(bool enabled) { reorderable_ = enabled; }

    void populate(const QStringList& paths) {
        clear();
        if (paths.isEmpty()) {
            auto* it = new QListWidgetItem(emptyText_);
            it->setFlags(Qt::NoItemFlags);
            addItem(it);
        } else {
            for (const QString& p : paths) {
                const QFileInfo fi(p);
                auto* it = new QListWidgetItem(fi.fileName());
                it->setData(Qt::UserRole, p);
                addItem(it);
            }
        }
        updateGrid();
        emit layoutChanged();
    }

    QStringList visiblePaths(QScrollArea* scrollArea) const {
        QStringList out;
        QRect vp = viewport()->rect();
        if (scrollArea && scrollArea->viewport()) {
            const QRect clip(viewport()->mapFrom(scrollArea->viewport(), QPoint(0, 0)),
                             scrollArea->viewport()->size());
            vp = vp.intersected(clip);
        }
        for (int row = 0; row < count(); ++row) {
            QListWidgetItem* it = item(row);
            if (!it || it->isHidden()) continue;
            const QString p = it->data(Qt::UserRole).toString();
            if (p.isEmpty()) continue;
            if (visualItemRect(it).intersects(vp)) {
                out.append(p);
            }
        }
        return out;
    }

signals:
    void openRequested(const QString& path);
    void favoriteToggleRequested(const QString& path);
    void orderChanged(const QStringList& paths);
    void layoutChanged();

protected:
    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && home_) {
            QListWidgetItem* it = itemAt(event->pos());
            if (it) {
                const QString p = it->data(Qt::UserRole).toString();
                if (!p.isEmpty() && homeCardStarHitRect(visualItemRect(it)).contains(event->pos())) {
                    emit favoriteToggleRequested(p);
                    event->accept();
                    return;
                }
            }
        }
        if (reorderable_ && event->button() == Qt::LeftButton) {
            QListWidgetItem* it = itemAt(event->pos());
            if (it && !it->isHidden() && !it->data(Qt::UserRole).toString().isEmpty()) {
                dragRow_ = row(it);
                dragStartPos_ = event->pos();
                dragging_ = false;
                dropTargetRow_ = -1;
            } else {
                dragRow_ = -1;
                dragging_ = false;
                dropTargetRow_ = -1;
            }
        }
        QListWidget::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (reorderable_ && dragRow_ >= 0 && (event->buttons() & Qt::LeftButton)) {
            if (!dragging_ &&
                (event->pos() - dragStartPos_).manhattanLength() >= QApplication::startDragDistance()) {
                dragging_ = true;
            }
            if (dragging_) {
                viewport()->setCursor(Qt::ClosedHandCursor);
                const int target = dropRowForPos(event->pos());
                if (target != dropTargetRow_) {
                    dropTargetRow_ = target;
                    viewport()->update();
                }
                event->accept();
                return;
            }
        }
        if (home_) {
            QListWidgetItem* it = itemAt(event->pos());
            if (it) {
                const QString p = it->data(Qt::UserRole).toString();
                if (!p.isEmpty() && homeCardStarHitRect(visualItemRect(it)).contains(event->pos())) {
                    viewport()->setCursor(Qt::PointingHandCursor);
                    QListWidget::mouseMoveEvent(event);
                    return;
                }
            }
        }
        viewport()->unsetCursor();
        QListWidget::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (dragging_) {
            const int from = dragRow_;
            const int to = dropTargetRow_;
            dragging_ = false;
            dragRow_ = -1;
            dropTargetRow_ = -1;
            viewport()->unsetCursor();
            viewport()->update();
            if (from >= 0 && to >= 0 && from != to && from < count() && to < count()) {
                QListWidgetItem* moved = takeItem(from);
                insertItem(to, moved);
                setCurrentItem(moved);
                updateGrid();
                QStringList ordered;
                for (int r = 0; r < count(); ++r) {
                    const QString p = item(r)->data(Qt::UserRole).toString();
                    if (!p.isEmpty()) {
                        ordered.append(p);
                    }
                }
                emit orderChanged(ordered);
            }
            event->accept();
            return;
        }
        dragRow_ = -1;
        dropTargetRow_ = -1;
        QListWidget::mouseReleaseEvent(event);
    }

    void paintEvent(QPaintEvent* event) override {
        QListWidget::paintEvent(event);
        if (!dragging_ || dragRow_ < 0 || dragRow_ >= count()) {
            return;
        }
        QPainter p(viewport());
        p.setRenderHint(QPainter::Antialiasing, true);
        const QRect srcRect = visualItemRect(item(dragRow_)).adjusted(6, 6, -6, -6);
        QColor overlay = palette().color(QPalette::Highlight);
        overlay.setAlpha(38);
        p.setPen(QPen(palette().color(QPalette::Highlight), 1.5, Qt::DashLine));
        p.setBrush(overlay);
        p.drawRoundedRect(QRectF(srcRect), 8.0, 8.0);
        if (dropTargetRow_ >= 0 && dropTargetRow_ < count() && dropTargetRow_ != dragRow_) {
            const QRect targetRect = visualItemRect(item(dropTargetRow_)).adjusted(6, 6, -6, -6);
            const int barX = (dropTargetRow_ < dragRow_) ? (targetRect.left() - 3) : (targetRect.right() + 1);
            p.setPen(Qt::NoPen);
            p.setBrush(palette().color(QPalette::Highlight));
            p.drawRoundedRect(QRectF(barX, targetRect.top() + 4, 3.0, std::max(8, targetRect.height() - 8)), 1.5, 1.5);
        }
    }

    void resizeEvent(QResizeEvent* event) override {
        QListWidget::resizeEvent(event);
        updateGrid();
    }

    void wheelEvent(QWheelEvent* event) override {
        event->ignore();
    }

private:
    void updateGrid() {
        const int w = std::max(1, viewport()->width() - 2);
        const int cols = std::max(1, w / kMinCellWidth);
        const bool empty = (count() == 0) || item(0)->data(Qt::UserRole).toString().isEmpty();
        const QSize cellSize = empty ? QSize(w, 56) : QSize(std::max(1, w / cols), kCellHeight);
        bool changed = (gridSize() != cellSize);
        columns_ = cols;
        if (changed) {
            setGridSize(cellSize);
        }
        const QSize hint = cellSize - QSize(2, 2);
        for (int row = 0; row < count(); ++row) {
            if (QListWidgetItem* it = item(row)) {
                if (it->sizeHint() != hint) {
                    it->setSizeHint(hint);
                    changed = true;
                }
            }
        }
        if (changed) {
            doItemsLayout();
            emit layoutChanged();
        }
    }

    int dropRowForPos(const QPoint& pos) const {
        if (count() == 0 || item(0)->data(Qt::UserRole).toString().isEmpty()) {
            return -1;
        }
        int lastVisible = -1;
        for (int r = count() - 1; r >= 0; --r) {
            if (!item(r)->isHidden() && !item(r)->data(Qt::UserRole).toString().isEmpty()) {
                lastVisible = r;
                break;
            }
        }
        if (lastVisible < 0) {
            return -1;
        }
        if (QListWidgetItem* hit = itemAt(pos)) {
            if (!hit->isHidden() && !hit->data(Qt::UserRole).toString().isEmpty()) {
                return row(hit);
            }
        }
        const QSize cell = gridSize();
        const int cols = std::max(1, columns_);
        const int col = std::clamp(pos.x() / std::max(1, cell.width()), 0, cols - 1);
        const int gridRow = std::max(0, pos.y() / std::max(1, cell.height()));
        return std::clamp(gridRow * cols + col, 0, lastVisible);
    }

    HomePage* home_ = nullptr;
    QString emptyText_;
    int columns_ = 1;
    bool reorderable_ = false;
    int dragRow_ = -1;
    int dropTargetRow_ = -1;
    bool dragging_ = false;
    QPoint dragStartPos_;
};

HomePage::HomePage(SettingsStore* settings, bool smokeMode, QWidget* parent)
    : QWidget(parent)
    , settings_(settings)
    , smokeMode_(smokeMode) {
    setObjectName(QStringLiteral("startPage"));

    rootLayout_ = new QVBoxLayout(this);
    rootLayout_->setContentsMargins(48, 34, 48, 38);
    rootLayout_->setSpacing(12);

    auto* title = new QLabel(QStringLiteral("Leaflet"), this);
    title->setObjectName(QStringLiteral("heroTitle"));
    QFont tf = title->font();
    tf.setPointSize(22);
    tf.setBold(true);
    title->setFont(tf);

    auto* modeLabel = new QLabel(trKo("리더 모드"), this);
    QFont mf = modeLabel->font();
    mf.setPointSize(14);
    mf.setBold(true);
    modeLabel->setFont(mf);

    const QString qaVer = qEnvironmentVariable("LEAFLET_QA_VERSION");
    const QString verText = qaVer.isEmpty()
                                ? QStringLiteral("v%1").arg(QStringLiteral(LEAFLET_APP_VERSION))
                                : QStringLiteral("v%1 · QA").arg(qaVer);
    auto* ver = new QLabel(verText, this);
    ver->setObjectName(QStringLiteral("subtitle"));

    auto* titleRow = new QHBoxLayout();
    titleRow->addWidget(title);
    titleRow->addSpacing(16);
    titleRow->addWidget(modeLabel);
    titleRow->addSpacing(8);
    titleRow->addWidget(ver);
    titleRow->addStretch(1);
    rootLayout_->addLayout(titleRow);

    auto* purpose = new QLabel(
        trKo("문서를 빠르게 읽고 검색할 수 있습니다."), this);
    purpose->setObjectName(QStringLiteral("subtitle"));
    purpose->setWordWrap(true);
    rootLayout_->addWidget(purpose);
    rootLayout_->addSpacing(8);

    openBtn_ = new QPushButton(trKo("파일 열기..."), this);
    openBtn_->setProperty("accent", true);
    openBtn_->setIcon(fluentIcon(QStringLiteral("open"), QColor(QStringLiteral("#ffffff")), 18));
    openBtn_->setIconSize(QSize(18, 18));
    openBtn_->setMinimumWidth(148);
    openBtn_->setCursor(Qt::PointingHandCursor);
    connect(openBtn_, &QPushButton::clicked, this, &HomePage::openFileDialogRequested);

    editorBtn_ = new QPushButton(trKo("편집기 열기"), this);
    editorBtn_->setIcon(fluentIcon(QStringLiteral("magic_wand"), QColor(), 18));
    editorBtn_->setIconSize(QSize(18, 18));
    editorBtn_->setToolTip(trKo("PDF 편집 작업 공간에서 문서를 편집합니다 (Ctrl+E)"));
    editorBtn_->setCursor(Qt::PointingHandCursor);
    connect(editorBtn_, &QPushButton::clicked, this, &HomePage::openEditorRequested);

    backBtn_ = new QPushButton(trKo("열어둔 문서로 돌아가기"), this);
    backBtn_->setIcon(fluentIcon(QStringLiteral("back"), QColor(), 18));
    backBtn_->setVisible(false);
    connect(backBtn_, &QPushButton::clicked, this, &HomePage::backToDocumentRequested);

    auto* btnRow = new QHBoxLayout();
    btnRow->addWidget(openBtn_);
    btnRow->addWidget(editorBtn_);
    btnRow->addWidget(backBtn_);
    btnRow->addStretch(1);
    rootLayout_->addLayout(btnRow);
    rootLayout_->addSpacing(8);

    fileScroll_ = new QScrollArea(this);
    fileScroll_->setObjectName(QStringLiteral("startFilesScroll"));
    fileScroll_->setFrameShape(QFrame::NoFrame);
    fileScroll_->setWidgetResizable(true);
    fileScroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    connect(fileScroll_->verticalScrollBar(), &QScrollBar::valueChanged,
            this, [this]() { scheduleVisiblePreviews(); });

    auto* files = new QWidget(fileScroll_);
    files->setObjectName(QStringLiteral("startFilesContent"));
    files->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    auto* filesLayout = new QVBoxLayout(files);
    filesLayout->setContentsMargins(0, 0, 0, 0);
    filesLayout->setSpacing(10);
    filesLayout->setSizeConstraint(QLayout::SetMinimumSize);
    fileScroll_->setWidget(files);
    rootLayout_->addWidget(fileScroll_, 1);

    favList_ = new HomeCardList(
        trKo("아직 즐겨찾기가 없습니다 — 최근 파일 카드를 우클릭하거나 별을 눌러 추가하세요."),
        this, files);
    favList_->setReorderable(true);
    connect(favList_, &HomeCardList::orderChanged, this, [this](const QStringList& displayOrder) {
        if (!settings_ || displayOrder.isEmpty()) return;
        QStringList stored = displayOrder;
        std::reverse(stored.begin(), stored.end());
        settings_->setFavorites(stored);
        fitFavorites();
        scheduleVisiblePreviews();
    });
    recentList_ = new HomeCardList(
        trKo("최근 연 파일이 없습니다."),
        this, files);
    for (HomeCardList* list : {favList_, recentList_}) {
        connect(list, &HomeCardList::favoriteToggleRequested, this, [this](const QString& path) {
            if (!settings_ || path.isEmpty()) return;
            settings_->toggleFavorite(path);
            refresh();
        });
    }

    auto* favHeading = new QHBoxLayout();
    auto* favTitle = new QLabel(trKo("★ 즐겨찾기"), files);
    favTitle->setProperty("role", QStringLiteral("cardTitle"));
    QFont hf = favTitle->font();
    hf.setBold(true);
    favTitle->setFont(hf);
    moreFavoritesBtn_ = new QPushButton(files);
    moreFavoritesBtn_->setVisible(false);
    connect(moreFavoritesBtn_, &QPushButton::clicked, this, &HomePage::toggleFavoritesExpanded);
    favHeading->addWidget(favTitle);
    favHeading->addStretch(1);
    favHeading->addWidget(moreFavoritesBtn_);
    filesLayout->addLayout(favHeading);
    filesLayout->addWidget(favList_);

    filesLayout->addSpacing(18);
    auto* recentTitle = new QLabel(trKo("최근 파일"), files);
    recentTitle->setProperty("role", QStringLiteral("cardTitle"));
    recentTitle->setFont(hf);
    filesLayout->addWidget(recentTitle);
    filesLayout->addWidget(recentList_);
    filesLayout->addStretch(1);

    const bool embeddedMode = QCoreApplication::arguments().contains(QStringLiteral("--embedded"));
    const bool readOnlyMode = QCoreApplication::arguments().contains(QStringLiteral("--read-only"));
    if (editorBtn_) {
        editorBtn_->setVisible(!embeddedMode && !readOnlyMode);
    }
    fileScroll_->setVisible(!embeddedMode);
    if (embeddedMode) {
        rootLayout_->addStretch(1);
    }

    layoutTimer_.setSingleShot(true);
    layoutTimer_.setInterval(0);
    connect(&layoutTimer_, &QTimer::timeout, this, &HomePage::fitFavorites);

    auto pruneHomePreviewCache = [](const QString& dirPath) {
        constexpr int kMaxHomePreviewFiles = 200;
        constexpr qint64 kMaxHomePreviewBytes = 64LL * 1024 * 1024;
        QDir dir(dirPath);
        if (!dir.exists()) return;
        const QFileInfoList entries = dir.entryInfoList(
            {QStringLiteral("*.png")}, QDir::Files, QDir::Time | QDir::Reversed);
        qint64 totalBytes = 0;
        for (const QFileInfo& e : entries) totalBytes += e.size();
        int remaining = static_cast<int>(entries.size());
        for (const QFileInfo& e : entries) {
            if (remaining <= kMaxHomePreviewFiles && totalBytes <= kMaxHomePreviewBytes) break;
            const qint64 sz = e.size();
            if (QFile::remove(e.absoluteFilePath())) {
                totalBytes -= sz;
                --remaining;
            }
        }
    };
    previewPruneTimer_.setSingleShot(true);
    previewPruneTimer_.setInterval(1500);
    connect(&previewPruneTimer_, &QTimer::timeout, this, [this, pruneHomePreviewCache]() {
        const QString dirPath = pendingPruneDir_;
        if (dirPath.isEmpty()) return;
        QThreadPool::globalInstance()->start([dirPath, pruneHomePreviewCache]() {
            pruneHomePreviewCache(dirPath);
        });
    });

    powerSaver_ = spdf_power::is_battery_saver_active();
    previewTimer_.setSingleShot(true);
    previewTimer_.setInterval(powerSaver_ ? 120 : 30);
    connect(&previewTimer_, &QTimer::timeout, this, [this, embeddedMode]() {
        if (smokeMode_ || embeddedMode || !isVisible() || windowMinimized_) return;
        const bool qaNoDiskCache = !qEnvironmentVariableIsEmpty("LEAFLET_QA_VERSION");
        const QString cacheDir = (!qaNoDiskCache && settings_) ? settings_->homePreviewCacheDir() : QString();
        const qreal dpr = std::clamp(devicePixelRatioF(), 1.0, 3.0);
        const int dprPct = qRound(dpr * 100.0);
        const int previewMaxDim = std::clamp(qRound(240.0 * dpr), 240, 640);
        const float previewScale = static_cast<float>(0.35 * dpr);
        if (dprPct > previewDprPct_) {
            previewDprPct_ = dprPct;
            previews_.clear();
        }
        auto cacheFileFor = [&cacheDir, previewMaxDim](const QString& path, const QFileInfo& fi) -> QString {
            Q_UNUSED(path);
            if (cacheDir.isEmpty()) return {};
            const QString key = QStringLiteral("%1|%2|%3|d%4")
                                    .arg(QDir::cleanPath(fi.absoluteFilePath()).toLower())
                                    .arg(fi.size())
                                    .arg(fi.lastModified().toMSecsSinceEpoch())
                                    .arg(previewMaxDim);
            const QByteArray digest = QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha256).toHex();
            return QDir(cacheDir).filePath(QString::fromLatin1(digest) + QStringLiteral(".png"));
        };
        QStringList targets;
        targets.append(favList_->visiblePaths(fileScroll_));
        targets.append(recentList_->visiblePaths(fileScroll_));
        struct Candidate {
            qint64 size = 0;
            QString path;
            QString key;
            QString cacheFile;
        };
        QVector<Candidate> jobs;
        QSet<QString> seen;
        for (const QString& p : targets) {
            const QString k = pathKey(p);
            if (seen.contains(k) || previews_.contains(k)) continue;
            seen.insert(k);
            const QFileInfo fi(p);
            if (!fi.exists() || !fi.isFile()) {
                previews_.insert(k, PreviewEntry{PreviewStatus::Missing, QImage()});
                continue;
            }
            const QString cacheFile = cacheFileFor(p, fi);
            if (!cacheFile.isEmpty() && QFileInfo::exists(cacheFile)) {
                QImage cached(cacheFile);
                if (!cached.isNull()) {
                    previews_.insert(k, PreviewEntry{PreviewStatus::Ready, cached});
                    favList_->viewport()->update();
                    recentList_->viewport()->update();
                    continue;
                }
            }
            previews_.insert(k, PreviewEntry{PreviewStatus::Pending, QImage()});
            jobs.append(Candidate{fi.size(), p, k, cacheFile});
        }
        std::stable_sort(jobs.begin(), jobs.end(), [](const Candidate& a, const Candidate& b) {
            return a.size > b.size;
        });
        for (const Candidate& job : jobs) {
            QPointer<HomePage> target(this);
            const QString p = job.path;
            const QString k = job.key;
            const QString cacheFile = job.cacheFile;
            const bool checkPdfEnc = !isHancomFile(p) && !isEpubFile(p);
            RasterWorkerPool::instance().enqueueRenderHomePreview(
                2,
                trKo("홈 미리보기"),
                p,
                previewScale,
                previewMaxDim,
                [target]() { return !target; },
                [target, p, k, cacheFile, checkPdfEnc](QImage image) {
                    QString committedDir;
                    if (!image.isNull() && !cacheFile.isEmpty() &&
                        (!checkPdfEnc || !PdfBridge::instance().isEncrypted(p))) {
                        const QString dirPath = QFileInfo(cacheFile).absolutePath();
                        QDir().mkpath(dirPath);
                        QSaveFile out(cacheFile);
                        if (out.open(QIODevice::WriteOnly)) {
                            image.save(&out, "PNG");
                            if (out.commit()) {
                                committedDir = dirPath;
                            }
                        }
                    }
                    const PreviewStatus status = image.isNull() ? PreviewStatus::Unavailable : PreviewStatus::Ready;
                    QMetaObject::invokeMethod(
                        qApp,
                        [target, k, status, committedDir, image = std::move(image)]() {
                            if (target) {
                                target->onPreviewReady(k, status, image);
                                if (!committedDir.isEmpty()) {
                                    target->pendingPruneDir_ = committedDir;
                                    target->previewPruneTimer_.start();
                                }
                            }
                        },
                        Qt::QueuedConnection);
                });
        }
    });

    connect(favList_, &HomeCardList::layoutChanged, this, [this]() {
        layoutTimer_.start();
        scheduleVisiblePreviews();
    });
    connect(recentList_, &HomeCardList::layoutChanged, this, [this]() {
        layoutTimer_.start();
        scheduleVisiblePreviews();
    });

    connect(favList_, &HomeCardList::openRequested, this, &HomePage::requestOpenPath);
    connect(recentList_, &HomeCardList::openRequested, this, &HomePage::requestOpenPath);
    connect(favList_, &QListWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        showContextMenu(favList_, pos, true);
    });
    connect(recentList_, &QListWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        showContextMenu(recentList_, pos, false);
    });

    refresh();
}

QString HomePage::pathKey(const QString& path) {
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath()).toLower();
}

HomePage::PreviewEntry HomePage::lookupPreview(const QString& path) const {
    return previews_.value(pathKey(path));
}

void HomePage::invalidatePreview(const QString& path) {
    if (path.isEmpty()) return;
    previews_.remove(pathKey(path));
    scheduleVisiblePreviews();
}

void HomePage::clearPreviewCache() {
    previews_.clear();
    if (favList_) favList_->viewport()->update();
    if (recentList_) recentList_->viewport()->update();
    if (isVisible()) {
        scheduleVisiblePreviews();
    }
}

bool HomePage::isFavoritePath(const QString& path) const {
    return favoriteKeys_.contains(pathKey(path));
}

void HomePage::setHasOpenTabs(bool hasTabs) {
    if (backBtn_) {
        if (!hasTabs) {
            backBtn_->setVisible(false);
        } else {
            backBtn_->setVisible(true);
        }
    }
}

void HomePage::setCurrentDocName(const QString& docName) {
    if (!backBtn_) return;
    if (docName.isEmpty()) {
        backBtn_->setVisible(false);
    } else {
        backBtn_->setText(trKo("← %1(으)로 돌아가기").arg(docName));
        backBtn_->setIcon(fluentIcon(QStringLiteral("back"), QColor(), 16));
        backBtn_->setVisible(true);
    }
}

void HomePage::applyTheme(bool dark) {
    dark_ = dark;
    favList_->viewport()->update();
    recentList_->viewport()->update();
}

void HomePage::refresh() {
    if (!settings_ || smokeMode_) return;
    QStringList favs = settings_->favorites();
    std::reverse(favs.begin(), favs.end());
    favoriteKeys_.clear();
    for (const QString& f : favs) {
        favoriteKeys_.insert(pathKey(f));
    }
    favList_->populate(favs);
    recentList_->populate(settings_->recentFiles());
    fitFavorites();
    scheduleVisiblePreviews();
}

void HomePage::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    const bool compact = height() < 520;
    const int side = (width() < 720) ? 24 : 48;
    rootLayout_->setContentsMargins(side, compact ? 18 : 34, side, compact ? 18 : 38);
    rootLayout_->setSpacing(compact ? 8 : 12);
    fitFavorites();
    scheduleVisiblePreviews();
}

void HomePage::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    scheduleVisiblePreviews();
}

void HomePage::setPowerSaver(bool enabled) {
    powerSaver_ = enabled;
    previewTimer_.setInterval(enabled ? 120 : 30);
}

void HomePage::setWindowMinimized(bool minimized) {
    windowMinimized_ = minimized;
    if (minimized) {
        previewTimer_.stop();
    } else if (isVisible()) {
        scheduleVisiblePreviews();
    }
}

void HomePage::fitFavorites() {
    int favCount = 0;
    for (int row = 0; row < favList_->count(); ++row) {
        if (!favList_->item(row)->data(Qt::UserRole).toString().isEmpty()) {
            ++favCount;
        }
    }
    const int cols = std::max(1, favList_->columns());
    const int totalRows = (favCount + cols - 1) / cols;
    const int defaultRows = (height() < 780) ? 1 : 2;
    const int rows = favoritesExpanded_ ? totalRows : std::min(defaultRows, totalRows);
    for (int row = 0; row < favList_->count(); ++row) {
        QListWidgetItem* it = favList_->item(row);
        const bool hidden = (favCount > 0) && (row >= rows * cols);
        if (it->isHidden() != hidden) {
            it->setHidden(hidden);
        }
    }
    favList_->setFixedHeight(rows > 0 ? (rows * kCellHeight + 2) : 56);
    moreFavoritesBtn_->setVisible(totalRows > defaultRows);
    moreFavoritesBtn_->setText(
        favoritesExpanded_ ? trKo("접기")
                           : trKo("모두 보기 (%1)").arg(favCount));

    const int recentCols = std::max(1, recentList_->columns());
    const int recentCount = recentList_->count();
    const bool empty = (recentCount == 0) || recentList_->item(0)->data(Qt::UserRole).toString().isEmpty();
    const int recentRows = (recentCount + recentCols - 1) / recentCols;
    recentList_->setFixedHeight(empty ? 56 : (recentRows * kCellHeight + 2));
}

void HomePage::toggleFavoritesExpanded() {
    favoritesExpanded_ = !favoritesExpanded_;
    fitFavorites();
    scheduleVisiblePreviews();
}

void HomePage::scheduleVisiblePreviews() {
    if (!smokeMode_ && isVisible()) {
        previewTimer_.start();
    }
}

void HomePage::onPreviewReady(const QString& key, PreviewStatus status, const QImage& image) {
    previews_.insert(key, PreviewEntry{status, image});
    favList_->viewport()->update();
    recentList_->viewport()->update();
}

void HomePage::showContextMenu(HomeCardList* list, const QPoint& pos, bool isFavoritesList) {
    QListWidgetItem* item = list->itemAt(pos);
    if (!item) return;
    const QString path = item->data(Qt::UserRole).toString();
    if (path.isEmpty()) return;

    QMenu menu(this);
    QAction* openAct = menu.addAction(fluentIcon(QStringLiteral("open")), trKo("열기"));
    const bool isFav = isFavoritePath(path);
    QAction* favAct = menu.addAction(
        fluentIcon(isFav ? QStringLiteral("star_filled") : QStringLiteral("star")),
        isFav ? trKo("즐겨찾기 해제") : trKo("즐겨찾기 추가"));
    QAction* revealAct = menu.addAction(trKo("폴더에서 보기"));
    QAction* removeAct = menu.addAction(
        fluentIcon(QStringLiteral("delete")),
        isFavoritesList ? trKo("즐겨찾기에서 제거") : trKo("최근 목록에서 제거"));

    QAction* chosen = menu.exec(list->viewport()->mapToGlobal(pos));
    if (chosen == openAct) {
        requestOpenPath(path);
    } else if (chosen == favAct) {
        settings_->toggleFavorite(path);
        refresh();
    } else if (chosen == revealAct) {
        revealInExplorer(path);
    } else if (chosen == removeAct) {
        if (isFavoritesList) {
            if (isFavoritePath(path)) settings_->toggleFavorite(path);
        } else {
            settings_->removeRecent(path);
        }
        refresh();
    }
}

void HomePage::requestOpenPath(const QString& path) {
    if (!QFileInfo::exists(path) && settings_) {
        const auto btn = QMessageBox::question(
            this,
            trKo("파일을 찾을 수 없음"),
            trKo("다음 파일이 이동되었거나 삭제되었습니다.\n\n%1\n\n목록에서 제거할까요?")
                .arg(QDir::toNativeSeparators(path)),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::Yes);
        if (btn == QMessageBox::Yes) {
            settings_->removeRecent(path);
            if (settings_->isFavorite(path)) {
                settings_->toggleFavorite(path);
            }
            refresh();
        }
        return;
    }
    emit openPathRequested(path);
}

void HomePage::revealInExplorer(const QString& path) {
    const QString native = QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath());
    if (QFileInfo::exists(native)) {
        QProcess::startDetached(QStringLiteral("explorer.exe"),
                                {QStringLiteral("/select,"), native});
    } else {
        QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(native).absolutePath()));
    }
}

#include "home_page.moc"
