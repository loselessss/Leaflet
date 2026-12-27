#include "annotation_dialog.h"
#include "hwpx_editor_dialog.h"
#include "i18n.h"
#include "page_organizer_dialog.h"
#include "pdf_tools_dialogs.h"
#include "native_editor.h"
#include "main_window.h"

#include "d2d_api.h"
#include "fluent_icons.h"
#include "fluent_theme.h"
#include "home_page.h"
#include "power_mode.h"
#include "raster_pool.h"
#include "scene_service.h"
#include "window_chrome.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QIcon>
#include <QInputDialog>
#include <QIntValidator>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QNetworkAccessManager>
#include <QNetworkInformation>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPageLayout>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QPixmap>
#include <QPointer>
#include <QPrintDialog>
#include <QPrintPreviewWidget>
#include <QPrinter>
#include <QPrinterInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QTextStream>
#include <QUrl>
#include <QProcessEnvironment>
#include <QProgressBar>
#include <QProgressDialog>
#include <QPushButton>
#include <QRectF>
#include <QResizeEvent>
#include <QRunnable>
#include <QSaveFile>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QShortcut>
#include <QShowEvent>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QStyledItemDelegate>
#include <QTabBar>
#include <QTabWidget>
#include <QTextBrowser>
#include <QThread>
#include <QThreadPool>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QVersionNumber>
#include <algorithm>
#include <functional>
#include <stack>
#include <windows.h>

#ifndef LEAFLET_APP_VERSION
#define LEAFLET_APP_VERSION "1.42.1"
#endif

namespace {

bool isSupportedDocument(const QString& path) {
    return path.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive) ||
           path.endsWith(QStringLiteral(".ai"), Qt::CaseInsensitive) ||
           path.endsWith(QStringLiteral(".eps"), Qt::CaseInsensitive) ||
           path.endsWith(QStringLiteral(".hwp"), Qt::CaseInsensitive) ||
           path.endsWith(QStringLiteral(".hwpx"), Qt::CaseInsensitive);
}

QString formatMainWindowTitle(const QString& docName = QString()) {
    const QString qaVer = qEnvironmentVariable("LEAFLET_QA_VERSION");
    const QString base = qaVer.isEmpty()
                             ? QStringLiteral("Leaflet")
                             : QStringLiteral("Leaflet [QA %1]").arg(qaVer);
    return docName.isEmpty() ? base : QStringLiteral("%1 — %2").arg(docName, base);
}

bool isMsixPackagedShell() {
    using Fn = LONG (WINAPI*)(UINT32*, PWSTR);
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    if (!k32) return false;
    auto fn = reinterpret_cast<Fn>(GetProcAddress(k32, "GetCurrentPackageFullName"));
    if (!fn) return false;
    UINT32 len = 0;
    const LONG rc = fn(&len, nullptr);
    return rc == 122 || rc == 0;
}

void applyWin32WindowIcons(QWidget* widget) {
    if (!widget) return;
    const HWND hwnd = reinterpret_cast<HWND>(widget->winId());
    if (!hwnd) return;
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    HICON hBig = static_cast<HICON>(LoadImageW(
        hInst, MAKEINTRESOURCEW(101), IMAGE_ICON,
        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
    HICON hSmall = static_cast<HICON>(LoadImageW(
        hInst, MAKEINTRESOURCEW(101), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
    if (hBig) {
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(hBig));
    }
    if (hSmall) {
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(hSmall));
    }
}

QString readTextAsset(const QString& relativePath) {
    const QString path = findAssetPath(relativePath);
    if (path.isEmpty()) return {};
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(f.readAll());
}

class ThumbnailDelegate : public QStyledItemDelegate {
public:
    static constexpr int kPadX = 5;
    static constexpr int kPadTop = 5;
    static constexpr int kLabelGap = 3;
    static constexpr int kLabelH = 19;
    static constexpr int kPadBottom = 5;
    static constexpr int kExtraVertical = kPadTop + kLabelGap + kLabelH + kPadBottom;

    explicit ThumbnailDelegate(const ThumbnailList* list, QObject* parent = nullptr)
        : QStyledItemDelegate(parent), list_(list) {}

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override;

private:
    const ThumbnailList* list_ = nullptr;
};

class OutlineTask : public QRunnable {
public:
    OutlineTask(QPointer<ReaderTab> tab, int gen, QString path)
        : tab_(std::move(tab)), gen_(gen), path_(std::move(path)) {}

    void run() override {
        QVector<PdfOutlineItem> items = PdfBridge::instance().outline(path_);
        QPointer<ReaderTab> tab = tab_;
        const int gen = gen_;
        QMetaObject::invokeMethod(
            qApp,
            [tab, gen, items = std::move(items)]() {
                if (tab) {
                    tab->applyOutline(gen, items);
                }
            },
            Qt::QueuedConnection
        );
    }

private:
    QPointer<ReaderTab> tab_;
    int gen_;
    QString path_;
};

class SearchTask : public QRunnable {
public:
    SearchTask(QPointer<ReaderTab> tab, int gen, QString path, QVector<QSizeF> pageSizes,
               int currentPage, QString query)
        : tab_(std::move(tab))
        , gen_(gen)
        , path_(std::move(path))
        , pageSizes_(std::move(pageSizes))
        , currentPage_(currentPage)
        , query_(std::move(query)) {}

    void run() override {
        QVector<Dx12Canvas::SearchHit> hits;
        const int pageCount = pageSizes_.size();
        const int totalHitsCap = 1000;
        for (int p = 0; p < pageCount && hits.size() < totalHitsCap; ++p) {
            const QVector<QRectF> rects = PdfBridge::instance().searchPage(path_, p, query_);
            for (const QRectF& r : rects) {
                hits.append(Dx12Canvas::SearchHit{p, r});
                if (hits.size() >= totalHitsCap) break;
            }
        }
        bool likelyScanned = false;
        if (hits.isEmpty() && pageCount > 0) {
            QVector<int> probePages;
            const auto addProbe = [&](int idx) {
                if (idx >= 0 && idx < pageCount && !probePages.contains(idx)) {
                    probePages.append(idx);
                }
            };
            addProbe(currentPage_);
            addProbe(0);
            addProbe(1);
            addProbe(2);
            likelyScanned = !probePages.isEmpty();
            for (int p : probePages) {
                const QSizeF sz = pageSizes_[p];
                const PdfSelection sel = PdfBridge::instance().selectText(
                    path_, p, QPointF(0.0, 0.0),
                    QPointF(std::max(1.0, sz.width()), std::max(1.0, sz.height())));
                if (!sel.text.trimmed().isEmpty()) {
                    likelyScanned = false;
                    break;
                }
            }
        }
        QPointer<ReaderTab> tab = tab_;
        const int gen = gen_;
        QMetaObject::invokeMethod(
            qApp,
            [tab, gen, hits = std::move(hits), likelyScanned]() {
                if (tab) {
                    tab->applySearchResults(gen, hits, likelyScanned);
                }
            },
            Qt::QueuedConnection
        );
    }

private:
    QPointer<ReaderTab> tab_;
    int gen_;
    QString path_;
    QVector<QSizeF> pageSizes_;
    int currentPage_;
    QString query_;
};

} // namespace

class ThumbnailList : public QListWidget {
public:
    std::function<void(int, QPointF)> onNavigateFraction;

    explicit ThumbnailList(QWidget* parent = nullptr) : QListWidget(parent) {
        setObjectName(QStringLiteral("thumbnailRail"));
        setViewMode(QListView::ListMode);
        setFlow(QListView::TopToBottom);
        setWrapping(false);
        setSpacing(4);
        setUniformItemSizes(false);
        setResizeMode(QListView::Adjust);
        setMovement(QListView::Static);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        setMouseTracking(true);
        setItemDelegate(new ThumbnailDelegate(this, this));
    }

    int viewportPage() const { return viewportPage_; }
    QRectF viewportRect() const { return viewportRect_; }
    int searchHitRotation() const { return searchHitRotation_; }
    QVector<QRectF> searchHitsForPage(int page) const { return searchHitsByPage_.value(page); }

    void setSearchHitOverlay(const QHash<int, QVector<QRectF>>& normHits, int viewRotation) {
        searchHitsByPage_ = normHits;
        searchHitRotation_ = ((viewRotation % 360) + 360) % 360;
        viewport()->update();
    }

    void setSearchHitRotation(int viewRotation) {
        const int rot = ((viewRotation % 360) + 360) % 360;
        if (searchHitRotation_ == rot) return;
        searchHitRotation_ = rot;
        if (!searchHitsByPage_.isEmpty()) {
            viewport()->update();
        }
    }

    void setPageFilter(const QSet<int>& pages) {
        filterActive_ = true;
        filteredPages_ = pages;
        for (int row = 0; row < count(); ++row) {
            setRowHidden(row, !pages.contains(row));
        }
        doItemsLayout();
    }

    void clearPageFilter() {
        if (!filterActive_) return;
        filterActive_ = false;
        filteredPages_.clear();
        for (int row = 0; row < count(); ++row) {
            setRowHidden(row, false);
        }
        doItemsLayout();
    }

    int visibleThumbnailCount() const {
        int visible = 0;
        for (int row = 0; row < count(); ++row) {
            if (!isRowHidden(row)) ++visible;
        }
        return visible;
    }

    void setViewportMarker(int page, const QRectF& frac) {
        const QRectF next = (!frac.isValid() || frac.isEmpty()) ? QRectF() : frac;
        if (viewportPage_ == page && viewportRect_ == next) {
            return;
        }
        const int prevPage = viewportPage_;
        viewportPage_ = page;
        viewportRect_ = next;
        if (prevPage >= 0 && prevPage < count()) {
            if (QListWidgetItem* it = item(prevPage)) {
                viewport()->update(visualItemRect(it));
            }
        }
        if (page >= 0 && page < count()) {
            if (QListWidgetItem* it = item(page)) {
                viewport()->update(visualItemRect(it));
            }
        }
    }

    QRectF imageRectForRow(int row) const {
        QListWidgetItem* it = (row >= 0 && row < count()) ? item(row) : nullptr;
        if (!it) return {};
        const QRect r = visualItemRect(it);
        if (r.isEmpty()) return {};
        const int imgW = std::max(24, r.width() - ThumbnailDelegate::kPadX * 2);
        const int imgH = std::max(24, r.height() - ThumbnailDelegate::kExtraVertical);
        return QRectF(r.left() + ThumbnailDelegate::kPadX, r.top() + ThumbnailDelegate::kPadTop, imgW, imgH);
    }

    void updateItemSizes() {
        const int vpW = std::max(80, viewport()->width());
        const int itemW = std::max(60, vpW - spacing() * 2);
        const int imgW = std::max(40, itemW - ThumbnailDelegate::kPadX * 2);
        bool changed = false;
        for (int row = 0; row < count(); ++row) {
            if (QListWidgetItem* it = item(row)) {
                const double aspectRaw = it->data(Qt::UserRole + 1).toDouble();
                const double aspect = (aspectRaw > 0.05) ? aspectRaw : 1.414;
                const int imgH = std::clamp(qRound(imgW * aspect), 32, qRound(imgW * 2.2));
                const QSize nextHint(itemW, imgH + ThumbnailDelegate::kExtraVertical);
                if (it->sizeHint() != nextHint) {
                    it->setSizeHint(nextHint);
                    changed = true;
                }
            }
        }
        if (changed) {
            doItemsLayout();
        }
    }

protected:
    void resizeEvent(QResizeEvent* event) override {
        QListWidget::resizeEvent(event);
        updateItemSizes();
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && !viewportRect_.isEmpty() && viewportPage_ >= 0) {
            const QRectF marker = markerRect();
            const QRectF imgRect = imageRectForRow(viewportPage_);
            if (!marker.isEmpty() && !imgRect.isEmpty() && marker.contains(event->position())) {
                draggingMarker_ = true;
                const double fx = (event->position().x() - imgRect.left()) / imgRect.width();
                const double fy = (event->position().y() - imgRect.top()) / imgRect.height();
                dragOffset_ = QPointF(fx - viewportRect_.x(), fy - viewportRect_.y());
                setCursor(Qt::ClosedHandCursor);
                event->accept();
                return;
            }
            if (!imgRect.isEmpty() && imgRect.contains(event->position()) && onNavigateFraction) {
                draggingMarker_ = true;
                const double w = std::clamp(viewportRect_.width(), 0.0, 1.0);
                const double h = std::clamp(viewportRect_.height(), 0.0, 1.0);
                dragOffset_ = QPointF(w * 0.5, h * 0.5);
                navigateMarkerTo(event->position(), imgRect);
                setCursor(Qt::ClosedHandCursor);
                event->accept();
                return;
            }
        }
        QListWidget::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (draggingMarker_ && viewportPage_ >= 0) {
            const QRectF imgRect = imageRectForRow(viewportPage_);
            if (!imgRect.isEmpty()) {
                navigateMarkerTo(event->position(), imgRect);
            }
            event->accept();
            return;
        }
        if (!viewportRect_.isEmpty() && viewportPage_ >= 0 && markerRect().contains(event->position())) {
            setCursor(Qt::OpenHandCursor);
        } else if (cursor().shape() == Qt::OpenHandCursor) {
            unsetCursor();
        }
        QListWidget::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (draggingMarker_ && event->button() == Qt::LeftButton) {
            draggingMarker_ = false;
            unsetCursor();
            event->accept();
            return;
        }
        QListWidget::mouseReleaseEvent(event);
    }

private:
    QRectF markerRect() const {
        if (viewportPage_ < 0 || viewportRect_.isEmpty()) return {};
        const QRectF imgRect = imageRectForRow(viewportPage_);
        if (imgRect.isEmpty()) return {};
        const double mw = std::max(4.0, viewportRect_.width() * imgRect.width());
        const double mh = std::max(4.0, viewportRect_.height() * imgRect.height());
        return QRectF(
            imgRect.left() + viewportRect_.x() * imgRect.width(),
            imgRect.top() + viewportRect_.y() * imgRect.height(),
            mw,
            mh);
    }

    void navigateMarkerTo(const QPointF& pos, const QRectF& imgRect) {
        if (!onNavigateFraction || viewportRect_.isEmpty()) return;
        const double fx = (pos.x() - imgRect.left()) / std::max(1.0, imgRect.width());
        const double fy = (pos.y() - imgRect.top()) / std::max(1.0, imgRect.height());
        const double w = std::clamp(viewportRect_.width(), 0.0, 1.0);
        const double h = std::clamp(viewportRect_.height(), 0.0, 1.0);
        const double left = std::clamp(fx - dragOffset_.x(), 0.0, 1.0 - w);
        const double top = std::clamp(fy - dragOffset_.y(), 0.0, 1.0 - h);
        onNavigateFraction(viewportPage_, QPointF(left + w * 0.5, top + h * 0.5));
    }

    int viewportPage_ = -1;
    QRectF viewportRect_;
    bool draggingMarker_ = false;
    QPointF dragOffset_;
    QHash<int, QVector<QRectF>> searchHitsByPage_;
    int searchHitRotation_ = 0;
    QSet<int> filteredPages_;
    bool filterActive_ = false;
};

void ThumbnailDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option,
                              const QModelIndex& index) const {
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setRenderHint(QPainter::SmoothPixmapTransform, true);

    const QPalette pal = option.palette;
    const bool selected = (option.state & QStyle::State_Selected) != 0;
    const bool hovered = (option.state & QStyle::State_MouseOver) != 0;

    if (selected || hovered) {
        QColor bg = pal.color(QPalette::Highlight);
        bg.setAlpha(selected ? 45 : 22);
        painter->setPen(Qt::NoPen);
        painter->setBrush(bg);
        painter->drawRoundedRect(QRectF(option.rect.adjusted(2, 1, -2, -1)), 6.0, 6.0);
    }

    const int imgW = std::max(24, option.rect.width() - kPadX * 2);
    const int imgH = std::max(24, option.rect.height() - kExtraVertical);
    const QRect imgRect(option.rect.left() + kPadX, option.rect.top() + kPadTop, imgW, imgH);

    painter->setPen(Qt::NoPen);
    painter->setBrush(QColor(QStringLiteral("#ffffff")));
    painter->drawRect(imgRect);

    const QImage thumb = index.data(Qt::UserRole).value<QImage>();
    if (!thumb.isNull()) {
        painter->drawImage(imgRect, thumb);
    }

    painter->setBrush(Qt::NoBrush);
    painter->setPen(QPen(pal.color(selected ? QPalette::Highlight : QPalette::Mid),
                         selected ? 1.5 : 1.0));
    painter->drawRect(QRectF(imgRect).adjusted(0.5, 0.5, -0.5, -0.5));

    if (list_) {
        const QVector<QRectF> normHits = list_->searchHitsForPage(index.row());
        if (!normHits.isEmpty()) {
            const int rot = list_->searchHitRotation();
            auto rotPoint = [rot](double nx, double ny) -> QPointF {
                switch (rot) {
                case 90:  return QPointF(1.0 - ny, nx);
                case 180: return QPointF(1.0 - nx, 1.0 - ny);
                case 270: return QPointF(ny, 1.0 - nx);
                default:  return QPointF(nx, ny);
                }
            };
            painter->save();
            painter->setClipRect(imgRect);
            painter->setBrush(QColor(255, 152, 0, 140));
            painter->setPen(QPen(QColor(230, 81, 0, 220), 1.0));
            for (const QRectF& nr : normHits) {
                const QPointF p1 = rotPoint(nr.left(), nr.top());
                const QPointF p2 = rotPoint(nr.right(), nr.bottom());
                const QRectF rn = QRectF(p1, p2).normalized();
                const QRectF tr(
                    imgRect.left() + rn.left() * imgRect.width(),
                    imgRect.top() + rn.top() * imgRect.height(),
                    std::max(3.0, rn.width() * imgRect.width()),
                    std::max(3.0, rn.height() * imgRect.height()));
                painter->drawRect(tr);
            }
            painter->restore();
        }
    }

    if (list_ && list_->viewportPage() == index.row() && !list_->viewportRect().isEmpty()) {
        const QRectF vf = list_->viewportRect();
        const double mw = std::max(4.0, vf.width() * imgRect.width());
        const double mh = std::max(4.0, vf.height() * imgRect.height());
        const QRectF marker(
            imgRect.left() + vf.x() * imgRect.width(),
            imgRect.top() + vf.y() * imgRect.height(),
            std::min(static_cast<double>(imgRect.width()), mw),
            std::min(static_cast<double>(imgRect.height()), mh));
        painter->save();
        painter->setClipRect(imgRect);
        painter->setRenderHint(QPainter::Antialiasing, false);
        painter->setBrush(QColor(0, 120, 215, 45));
        painter->setPen(QPen(QColor(0, 100, 210), 2.0));
        painter->drawRect(marker.adjusted(0.5, 0.5, -0.5, -0.5));
        painter->restore();
    }

    const QRect labelRect(
        option.rect.left() + 4,
        imgRect.bottom() + 1 + kLabelGap,
        option.rect.width() - 8,
        kLabelH);
    QFont font = option.font;
    font.setPointSizeF(std::max(8.0, font.pointSizeF() - 0.5));
    if (selected) font.setBold(true);
    painter->setFont(font);
    painter->setPen(pal.color(selected ? QPalette::Highlight : QPalette::Text));
    painter->drawText(labelRect, Qt::AlignHCenter | Qt::AlignVCenter,
                      index.data(Qt::DisplayRole).toString());

    painter->restore();
}

ReaderTab::ReaderTab(
    SceneService* service, int sidebarWidth, bool cpuDefault, bool darkTheme, bool docNight,
    QWidget* parent)
    : QWidget(parent)
    , thumbGenToken_(std::make_shared<std::atomic<int>>(0))
    , formGenToken_(std::make_shared<std::atomic<int>>(0)) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    infoBanner_ = new QFrame(this);
    infoBanner_->setObjectName(QStringLiteral("editorModeBanner"));
    infoBanner_->setVisible(false);
    auto* infoLayout = new QHBoxLayout(infoBanner_);
    infoLayout->setContentsMargins(12, 5, 10, 5);
    infoLayout->setSpacing(8);
    infoBannerLabel_ = new QLabel(infoBanner_);
    infoBannerToggleBtn_ = new QToolButton(infoBanner_);
    infoBannerToggleBtn_->setText(QStringLiteral("양식 강조"));
    infoBannerToggleBtn_->setCheckable(true);
    infoBannerToggleBtn_->setChecked(true);
    infoBannerToggleBtn_->setCursor(Qt::PointingHandCursor);
    infoBannerCloseBtn_ = new QToolButton(infoBanner_);
    infoBannerCloseBtn_->setText(trKo("닫기"));
    infoBannerCloseBtn_->setCursor(Qt::PointingHandCursor);
    infoLayout->addWidget(infoBannerLabel_, 1);
    infoLayout->addWidget(infoBannerToggleBtn_);
    infoLayout->addWidget(infoBannerCloseBtn_);
    layout->addWidget(infoBanner_);

    splitter_ = new QSplitter(Qt::Horizontal, this);

    sidebarContainer_ = new QWidget(splitter_);
    sidebarContainer_->setMinimumWidth(130);
    sidebarContainer_->setMaximumWidth(360);
    auto* sidebarLayout = new QVBoxLayout(sidebarContainer_);
    sidebarLayout->setContentsMargins(0, 0, 0, 0);
    sidebarLayout->setSpacing(0);

    sidebarHeader_ = new QWidget(sidebarContainer_);
    sidebarHeader_->setObjectName(QStringLiteral("sidebarHeader"));
    auto* headerLayout = new QHBoxLayout(sidebarHeader_);
    headerLayout->setContentsMargins(8, 4, 8, 4);
    headerLayout->setSpacing(4);

    sidebarTitleBtn_ = new QToolButton(sidebarHeader_);
    sidebarTitleBtn_->setObjectName(QStringLiteral("sidebarTitleBtn"));
    sidebarTitleBtn_->setText(trKo("페이지 미리보기"));
    sidebarTitleBtn_->setToolTip(QStringLiteral("페이지 미리보기 / 책갈피 전환"));
    connect(sidebarTitleBtn_, &QToolButton::clicked, this, [this]() {
        if (sidebarMode_ == QStringLiteral("thumbnails")) {
            setSidebarMode(QStringLiteral("bookmarks"));
        } else if (sidebarMode_ == QStringLiteral("bookmarks")) {
            setSidebarMode(QStringLiteral("thumbnails"));
        }
    });

    sidebarCloseBtn_ = new QToolButton(sidebarHeader_);
    sidebarCloseBtn_->setObjectName(QStringLiteral("sidebarCloseButton"));
    sidebarCloseBtn_->setIcon(fluentIcon(QStringLiteral("close"), QColor(), 14));
    sidebarCloseBtn_->setIconSize(QSize(14, 14));
    sidebarCloseBtn_->setFixedSize(24, 24);
    sidebarCloseBtn_->setToolTip(trKo("왼쪽 패널 닫기"));
    sidebarCloseBtn_->setAccessibleName(trKo("왼쪽 패널 닫기"));
    connect(sidebarCloseBtn_, &QToolButton::clicked, this, [this]() {
        if (sidebarMode_ == QStringLiteral("search")) {
            closeSearch();
        } else {
            setSidebarMode(QStringLiteral("none"));
        }
    });

    headerLayout->addWidget(sidebarTitleBtn_);
    headerLayout->addStretch(1);
    headerLayout->addWidget(sidebarCloseBtn_);
    sidebarLayout->addWidget(sidebarHeader_);

    searchBar_ = new QWidget(sidebarContainer_);
    searchBar_->setObjectName(QStringLiteral("searchBar"));
    searchBar_->setVisible(false);
    auto* searchLayout = new QVBoxLayout(searchBar_);
    searchLayout->setContentsMargins(8, 4, 8, 6);
    searchLayout->setSpacing(4);

    searchEdit_ = new QLineEdit(searchBar_);
    searchEdit_->setPlaceholderText(QStringLiteral("문서에서 찾기"));
    searchEdit_->setToolTip(QStringLiteral("검색어를 입력하면 바로 찾습니다"));
    searchEdit_->setClearButtonEnabled(true);
    searchEdit_->addAction(fluentIcon(QStringLiteral("search"), QColor(), 16), QLineEdit::LeadingPosition);
    searchLayout->addWidget(searchEdit_);

    auto* searchControls = new QHBoxLayout();
    searchControls->setContentsMargins(0, 0, 0, 0);
    searchControls->setSpacing(4);
    searchCountLabel_ = new QLabel(QString(), searchBar_);
    searchCountLabel_->setProperty("role", QStringLiteral("secondary"));
    searchThumbFilterBtn_ = new QToolButton(searchBar_);
    searchThumbFilterBtn_->setText(trKo("썸네일"));
    searchThumbFilterBtn_->setCheckable(true);
    searchThumbFilterBtn_->setToolTip(trKo("검색 결과가 있는 페이지만 썸네일로 보기"));
    searchPrevBtn_ = new QToolButton(searchBar_);
    searchPrevBtn_->setIcon(fluentIcon(QStringLiteral("chevron_up"), QColor(), 16));
    searchPrevBtn_->setIconSize(QSize(16, 16));
    searchPrevBtn_->setToolTip(trKo("이전 결과 (Shift+F3)"));
    searchNextBtn_ = new QToolButton(searchBar_);
    searchNextBtn_->setIcon(fluentIcon(QStringLiteral("chevron_down"), QColor(), 16));
    searchNextBtn_->setIconSize(QSize(16, 16));
    searchNextBtn_->setToolTip(trKo("다음 결과 (F3)"));

    searchControls->addWidget(searchCountLabel_, 1);
    searchControls->addWidget(searchThumbFilterBtn_);
    searchControls->addWidget(searchPrevBtn_);
    searchControls->addWidget(searchNextBtn_);
    searchLayout->addLayout(searchControls);

    searchOcrBanner_ = new QFrame(searchBar_);
    searchOcrBanner_->setObjectName(QStringLiteral("searchOcrBanner"));
    searchOcrBanner_->setVisible(false);
    auto* ocrBannerLayout = new QVBoxLayout(searchOcrBanner_);
    ocrBannerLayout->setContentsMargins(6, 6, 6, 6);
    ocrBannerLayout->setSpacing(4);
    searchOcrLabel_ = new QLabel(trKo("텍스트가 없는 스캔 문서일 수 있습니다."), searchOcrBanner_);
    searchOcrLabel_->setWordWrap(true);
    searchOcrBtn_ = new QPushButton(trKo("문서 OCR..."), searchOcrBanner_);
    searchOcrBtn_->setCursor(Qt::PointingHandCursor);
    ocrBannerLayout->addWidget(searchOcrLabel_);
    ocrBannerLayout->addWidget(searchOcrBtn_);
    searchLayout->addWidget(searchOcrBanner_);
    sidebarLayout->addWidget(searchBar_);

    sidebarStack_ = new QStackedWidget(sidebarContainer_);

    thumbs_ = new ThumbnailList(sidebarStack_);

    pageList_ = new QListWidget(sidebarStack_);
    pageList_->setObjectName(QStringLiteral("compactPageList"));
    connect(pageList_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row >= 0 && row < canvas_->pageCount() && row != canvas_->currentPage()) {
            goToPageWithHistory(row);
        }
    });

    outlineTree_ = new QTreeWidget(sidebarStack_);
    outlineTree_->setObjectName(QStringLiteral("bookmarkTree"));
    outlineTree_->setHeaderHidden(true);
    outlineTree_->setIndentation(14);
    outlineTree_->setAnimated(true);

    searchResultList_ = new QListWidget(sidebarStack_);
    searchResultList_->setObjectName(QStringLiteral("searchResultList"));

    sidebarStack_->addWidget(thumbs_);
    sidebarStack_->addWidget(pageList_);
    sidebarStack_->addWidget(outlineTree_);
    sidebarStack_->addWidget(searchResultList_);
    sidebarLayout->addWidget(sidebarStack_, 1);

    auto* rightPane = new QWidget(splitter_);
    auto* rightVBox = new QVBoxLayout(rightPane);
    rightVBox->setContentsMargins(0, 0, 0, 0);
    rightVBox->setSpacing(0);

    auto* canvasGridWidget = new QWidget(rightPane);
    auto* grid = new QGridLayout(canvasGridWidget);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setSpacing(0);

    canvas_ = new Dx12Canvas(service, canvasGridWidget);
    canvas_->setCpuMode(cpuDefault);
    canvas_->setDarkTheme(darkTheme);
    canvas_->setDocumentNight(docNight);

    vScroll_ = new QScrollBar(Qt::Vertical, canvasGridWidget);
    hScroll_ = new QScrollBar(Qt::Horizontal, canvasGridWidget);
    grid->addWidget(canvas_, 0, 0);
    grid->addWidget(vScroll_, 0, 1);
    grid->addWidget(hScroll_, 1, 0);
    grid->setRowStretch(0, 1);
    grid->setColumnStretch(0, 1);
    rightVBox->addWidget(canvasGridWidget, 1);

    splitter_->addWidget(sidebarContainer_);
    splitter_->addWidget(rightPane);
    splitter_->setCollapsible(0, true);
    splitter_->setCollapsible(1, false);
    splitter_->setStretchFactor(0, 0);
    splitter_->setStretchFactor(1, 1);
    splitter_->setSizes({std::clamp(sidebarWidth, 130, 360), 920});
    connect(splitter_, &QSplitter::splitterMoved, this, [this](int, int) {
        if (sidebarContainer_->isVisible()) {
            const QList<int> sz = splitter_->sizes();
            if (!sz.isEmpty() && sz[0] >= 130) {
                emit sidebarWidthChanged(sz[0]);
            }
        }
    });
    layout->addWidget(splitter_);

    searchDebounce_.setSingleShot(true);
    searchDebounce_.setInterval(180);
    connect(&searchDebounce_, &QTimer::timeout, this, &ReaderTab::runSearch);
    connect(searchEdit_, &QLineEdit::textChanged, this, [this](const QString& txt) {
        if (txt.trimmed().isEmpty()) {
            runSearch();
        } else {
            searchDebounce_.start();
        }
    });
    connect(searchEdit_, &QLineEdit::returnPressed, this, [this]() {
        if (QApplication::keyboardModifiers() & Qt::ShiftModifier) {
            prevSearchHit();
        } else {
            nextSearchHit();
        }
    });
    connect(searchPrevBtn_, &QToolButton::clicked, this, &ReaderTab::prevSearchHit);
    connect(searchNextBtn_, &QToolButton::clicked, this, &ReaderTab::nextSearchHit);
    connect(searchThumbFilterBtn_, &QToolButton::toggled, this, [this](bool) {
        applySearchThumbnailFilter();
    });
    connect(searchOcrBtn_, &QPushButton::clicked, this, &ReaderTab::requestOcr);
    connect(searchResultList_, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (!item) return;
        const int idx = item->data(Qt::UserRole).toInt();
        if (idx >= 0 && idx < searchHits_.size()) {
            currentHitIndex_ = idx;
            updateSearchCountLabel();
            recordHistory(searchHits_[idx].pageIndex);
            canvas_->scrollToSearchHit(idx);
            emit tabUpdated();
        }
    });

    connect(canvas_, &Dx12Canvas::scrollMetricsChanged, this, &ReaderTab::syncScrollbars);
    connect(vScroll_, &QScrollBar::valueChanged, this, [this](int val) {
        canvas_->setScrollY(static_cast<double>(val));
    });
    connect(hScroll_, &QScrollBar::valueChanged, this, [this](int val) {
        canvas_->setScrollX(static_cast<double>(val));
    });

    connect(thumbs_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row >= 0 && row < canvas_->pageCount() && row != canvas_->currentPage()) {
            goToPageWithHistory(row);
        }
    });
    connect(thumbs_->verticalScrollBar(), &QScrollBar::valueChanged, this, [this]() {
        requestVisibleThumbnails();
    });
    connect(outlineTree_, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item, int) {
        if (!item) return;
        const int page = item->data(0, Qt::UserRole).toInt();
        if (page >= 0 && page < canvas_->pageCount()) {
            goToPageWithHistory(page);
        }
    });
    outlineTree_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(outlineTree_, &QTreeWidget::customContextMenuRequested,
            this, &ReaderTab::onOutlineContextMenu);

    connect(canvas_, &Dx12Canvas::linkActivated, this, [this](const PdfLink& link) {
        if (!link.external && link.targetPage >= 0 && link.targetPage < canvas_->pageCount()) {
            goToPageWithHistory(link.targetPage);
            return;
        }
        if (link.external && !link.uri.isEmpty()) {
            const QUrl url(link.uri);
            const QString scheme = url.scheme().toLower();
            if (scheme == QStringLiteral("http") || scheme == QStringLiteral("https") ||
                scheme == QStringLiteral("mailto")) {
                QDesktopServices::openUrl(url);
            } else {
                emit canvas_->statusMessage(QStringLiteral("지원하지 않거나 안전하지 않은 링크 형식입니다."));
            }
        }
    });
    connect(canvas_, &Dx12Canvas::navigateBackRequested, this, [this]() { navigateHistory(true); });
    connect(canvas_, &Dx12Canvas::navigateForwardRequested, this, [this]() { navigateHistory(false); });
    connect(canvas_, &Dx12Canvas::notePlaceRequested, this, [this](int pageIndex, const QPointF& pagePt) {
        bool ok = false;
        const QString text = QInputDialog::getMultiLineText(
            this, trKo("메모 추가"), QStringLiteral("메모 내용"), QString(), &ok);
        if (!ok || text.trimmed().isEmpty()) return;
        QJsonObject op{
            {QStringLiteral("action"), QStringLiteral("note")},
            {QStringLiteral("page"), pageIndex},
            {QStringLiteral("x"), pagePt.x()},
            {QStringLiteral("y"), pagePt.y()},
            {QStringLiteral("text"), text},
        };
        applyReaderAnnotationOp(op, QStringLiteral("메모를 추가했습니다 (Ctrl+S로 저장)."));
    });
    connect(canvas_, &Dx12Canvas::highlightSelectionRequested, this, &ReaderTab::highlightSelection);
    connect(infoBannerToggleBtn_, &QToolButton::toggled, this, [this](bool on) {
        if (canvas_) canvas_->setFormHighlightEnabled(on);
    });
    connect(infoBannerCloseBtn_, &QToolButton::clicked, this, [this]() {
        if (canvas_ && canvas_->editOverlayMode() == Dx12Canvas::EditOverlayMode::PlaceStamp) {
            hasPendingStamp_ = false;
            canvas_->clearStampPreview();
            canvas_->setEditOverlayMode(Dx12Canvas::EditOverlayMode::None);
        } else {
            formBannerDismissed_ = true;
        }
        updateInfoBanner();
    });
    connect(canvas_, &Dx12Canvas::editOverlayModeChanged, this, [this](Dx12Canvas::EditOverlayMode mode) {
        if (embeddedInEditor_) return;
        if (mode != Dx12Canvas::EditOverlayMode::PlaceStamp && hasPendingStamp_) {
            hasPendingStamp_ = false;
            canvas_->clearStampPreview();
        }
        updateInfoBanner();
    });
    connect(canvas_, &Dx12Canvas::stampRectSelected, this, [this](int pageIndex, const QRectF& pageRect) {
        if (embeddedInEditor_ || !hasPendingStamp_) return;
        const SignatureResult stamp = pendingStamp_;
        hasPendingStamp_ = false;
        canvas_->clearStampPreview();
        updateInfoBanner();
        if (stamp.image.isNull()) return;
        QByteArray pngBytes;
        QBuffer buf(&pngBytes);
        buf.open(QIODevice::WriteOnly);
        if (!stamp.image.save(&buf, "PNG")) return;
        QJsonArray ops;
        ops.append(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("stamp_image")},
            {QStringLiteral("page"), pageIndex},
            {QStringLiteral("rect"), QJsonArray{pageRect.left(), pageRect.top(), pageRect.right(), pageRect.bottom()}},
            {QStringLiteral("image_base64"), QString::fromLatin1(pngBytes.toBase64())},
            {QStringLiteral("opacity"), stamp.opacity},
        });
        applyInPlaceEdit(ops, QStringLiteral("서명/도장을 삽입했습니다."));
    });
    connect(canvas_, &Dx12Canvas::formWidgetClicked, this, [this](const PdfFormWidget& widget, const QRect& globalRect) {
        if (embeddedInEditor_ || widget.readonly || !formEditable_) return;
        if (widget.type == QLatin1String("checkbox")) {
            QJsonArray ops;
            ops.append(QJsonObject{
                {QStringLiteral("action"), QStringLiteral("set_form_field")},
                {QStringLiteral("page"), widget.pageIndex},
                {QStringLiteral("xref"), widget.xref},
                {QStringLiteral("name"), widget.name},
                {QStringLiteral("toggle"), true},
            });
            applyInPlaceEdit(ops, QStringLiteral("양식 항목을 저장했습니다."));
        } else if (widget.type == QLatin1String("radio")) {
            QJsonArray ops;
            ops.append(QJsonObject{
                {QStringLiteral("action"), QStringLiteral("set_form_field")},
                {QStringLiteral("page"), widget.pageIndex},
                {QStringLiteral("xref"), widget.xref},
                {QStringLiteral("name"), widget.name},
                {QStringLiteral("checked"), true},
            });
            applyInPlaceEdit(ops, QStringLiteral("양식 선택을 저장했습니다."));
        } else if (widget.type == QLatin1String("signature")) {
            SignatureResult res;
            if (!showSignatureDialog(this, canvas_ && canvas_->isDarkTheme(), &res)) return;
            QByteArray pngBytes;
            QBuffer buf(&pngBytes);
            buf.open(QIODevice::WriteOnly);
            if (!res.image.save(&buf, "PNG")) return;
            QJsonArray ops;
            ops.append(QJsonObject{
                {QStringLiteral("action"), QStringLiteral("stamp_image")},
                {QStringLiteral("page"), widget.pageIndex},
                {QStringLiteral("rect"), QJsonArray{widget.rect.left(), widget.rect.top(), widget.rect.right(), widget.rect.bottom()}},
                {QStringLiteral("image_base64"), QString::fromLatin1(pngBytes.toBase64())},
                {QStringLiteral("opacity"), res.opacity},
            });
            applyInPlaceEdit(ops, QStringLiteral("서명을 삽입했습니다."));
        } else if (widget.type == QLatin1String("text") ||
                   widget.type == QLatin1String("combobox") ||
                   widget.type == QLatin1String("listbox")) {
            showFormFieldPopup(
                this, widget, globalRect, canvas_ && canvas_->isDarkTheme(),
                [this](const QJsonObject& op) {
                    QJsonArray ops;
                    ops.append(op);
                    applyInPlaceEdit(ops, QStringLiteral("양식 입력을 저장했습니다."));
                });
        }
    });

    connect(canvas_, &Dx12Canvas::pageChanged, this, [this](int page) {
        if (page >= 0 && page < thumbs_->count() && thumbs_->currentRow() != page) {
            thumbs_->blockSignals(true);
            thumbs_->setCurrentRow(page);
            thumbs_->blockSignals(false);
        }
        if (pageList_ && page >= 0 && page < pageList_->count() && pageList_->currentRow() != page) {
            pageList_->blockSignals(true);
            pageList_->setCurrentRow(page);
            pageList_->blockSignals(false);
        }
        requestVisibleThumbnails();
        emit tabUpdated();
    });
    connect(canvas_, &Dx12Canvas::diagnosticsChanged, this, &ReaderTab::tabUpdated);
    connect(canvas_, &Dx12Canvas::zoomChanged, this, &ReaderTab::tabUpdated);
    connect(canvas_, &Dx12Canvas::toolModeChanged, this, [this]() { emit tabUpdated(); });
    connect(canvas_, &Dx12Canvas::selectionChanged, this, [this]() { emit tabUpdated(); });
    connect(canvas_, &Dx12Canvas::viewportFractionChanged, this, [this](int page, const QRectF& frac) {
        if (thumbs_) {
            thumbs_->setViewportMarker(page, frac);
        }
    });
    connect(canvas_, &Dx12Canvas::cpuPageRendered, this, [this](int page, const QImage& image) {
        if (!thumbs_ || page < 0 || page >= thumbs_->count() || image.isNull()) {
            return;
        }
        const int maxDim = std::clamp(
            qRound(std::max(120, thumbs_->viewport()->width()) * devicePixelRatioF()), 240, 640);
        const QImage scaled = (image.width() > maxDim || image.height() > maxDim)
                                  ? image.scaled(maxDim, maxDim, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                                  : image;
        requestedThumbs_.insert(page);
        applyThumbnail(thumbGen_, page, scaled);
    });
    thumbs_->onNavigateFraction = [this](int page, QPointF normCenter) {
        if (page != canvas_->currentPage()) {
            recordHistory(page);
        }
        canvas_->centerOnPageFraction(page, normCenter);
    };
}

ReaderTab::~ReaderTab() {
    ++thumbGen_;
    if (thumbGenToken_) {
        thumbGenToken_->store(thumbGen_, std::memory_order_relaxed);
    }
    ++outlineGen_;
    ++searchGen_;
    if (rhwpProcess_ && rhwpProcess_->state() != QProcess::NotRunning) {
        rhwpProcess_->kill();
        rhwpProcess_->waitForFinished(1500);
    }
}

void ReaderTab::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    requestVisibleThumbnails();
    if (thumbs_ && canvas_) {
        thumbs_->setViewportMarker(canvas_->currentPage(), canvas_->currentPageVisibleFraction());
    }
}

void ReaderTab::hideEvent(QHideEvent* event) {
    ++thumbGen_;
    if (thumbGenToken_) {
        thumbGenToken_->store(thumbGen_, std::memory_order_relaxed);
    }
    if (thumbs_) {
        for (int row = 0; row < thumbs_->count(); ++row) {
            if (QListWidgetItem* it = thumbs_->item(row)) {
                if (it->data(Qt::UserRole).isNull()) {
                    requestedThumbs_.remove(row);
                }
            }
        }
    }
    QWidget::hideEvent(event);
}

bool ReaderTab::openPath(const QString& path, QString* errorOut) {
    displayPath_ = path;
    const bool isHwp = path.endsWith(QStringLiteral(".hwp"), Qt::CaseInsensitive);
    const bool isHwpx = path.endsWith(QStringLiteral(".hwpx"), Qt::CaseInsensitive);
    isHwpx_ = isHwp || isHwpx;
    hancomLabel_ = isHwp ? QStringLiteral("HWP")
                         : (isHwpx ? QStringLiteral("HWPX") : QString());
    hwpxReloadTimer_.setSingleShot(true);
    hwpxReloadTimer_.setInterval(500);
    connect(&hwpxReloadTimer_, &QTimer::timeout, this, [this]() {
        if (!isHwpx_ || displayPath_.isEmpty() || !QFileInfo::exists(displayPath_)) return;
        if (hwpxWatcher_ && !hwpxWatcher_->files().contains(displayPath_)) {
            hwpxWatcher_->addPath(displayPath_);
        }
        hwpxSavedView_ = captureViewState();
        QString err;
        startHwpxConversion(displayPath_, &err);
    });
    hwpxWatcher_ = new QFileSystemWatcher(this);
    connect(hwpxWatcher_, &QFileSystemWatcher::fileChanged, this, [this](const QString&) {
        if (isHwpx_) hwpxReloadTimer_.start();
    });
    if (isHwpx_) {
        if (hwpxWatcher_ && !displayPath_.isEmpty() && QFileInfo::exists(displayPath_)) {
            hwpxWatcher_->addPath(displayPath_);
        }
        return startHwpxConversion(path, errorOut);
    }
    return openPdfInternal(path, errorOut);
}

ReadingPosition ReaderTab::captureViewState() const {
    ReadingPosition pos;
    if (!canvas_ || !canvas_->hasDocument()) return pos;
    pos.page = canvas_->currentPage();
    pos.zoom = canvas_->zoom();
    pos.scrollX = canvas_->scrollX();
    pos.scrollY = canvas_->scrollY();
    pos.twoPage = canvas_->isTwoPageMode();
    pos.rotation = canvas_->viewRotation();
    pos.valid = true;
    return pos;
}

void ReaderTab::applyViewState(const ReadingPosition& pos) {
    if (!canvas_ || !canvas_->hasDocument() || !pos.valid) return;
    canvas_->applyViewState(pos.page, pos.zoom, pos.scrollX, pos.scrollY, pos.twoPage, pos.rotation);
}

bool ReaderTab::openPdfInternal(const QString& pdfPath, QString* errorOut) {
    PdfInfo info = PdfBridge::instance().inspect(pdfPath);
    if (!info.ok && info.needsPassword) {
        const QStringList appArgs = QCoreApplication::arguments();
        const bool isSmoke = appArgs.contains(QStringLiteral("--smoke")) ||
                             appArgs.contains(QStringLiteral("--smoke-pan-zoom"));
        if (isSmoke) {
            const QString smokePw = qEnvironmentVariable("LEAFLET_SMOKE_PASSWORD");
            if (!PdfBridge::instance().authenticate(pdfPath, smokePw)) {
                if (errorOut) *errorOut = QStringLiteral("암호가 올바르지 않습니다.");
                return false;
            }
            info = PdfBridge::instance().inspect(pdfPath);
        } else {
            QString prompt = QStringLiteral("이 문서는 암호로 보호되어 있습니다.\n암호를 입력하세요:");
            while (true) {
                bool accepted = false;
                const QString pw = QInputDialog::getText(
                    this,
                    QStringLiteral("PDF 암호 입력"),
                    prompt,
                    QLineEdit::Password,
                    QString(),
                    &accepted);
                if (!accepted) {
                    if (errorOut) *errorOut = QStringLiteral("암호 입력이 취소되었습니다.");
                    return false;
                }
                if (PdfBridge::instance().authenticate(pdfPath, pw)) {
                    info = PdfBridge::instance().inspect(pdfPath);
                    break;
                }
                prompt = QStringLiteral("암호가 올바르지 않습니다.\n다시 입력하세요:");
            }
        }
    }
    if (!info.ok) {
        if (errorOut) *errorOut = info.error;
        return false;
    }
    preparing_ = false;
    renderPdfPath_ = pdfPath;
    navHistory_ = {0};
    navHistoryIdx_ = 0;
    canvas_->setDocument(renderPdfPath_, info);
    populateThumbnails();
    startOutlineLoad();
    startFormWidgetLoad();
    if (!isHwpx_ && !displayPath_.isEmpty() && pdfPath == displayPath_) {
        tryLoadAnnotationSidecar();
    }
    emit tabUpdated();
    return true;
}

bool ReaderTab::reloadEditedPdf(const QString& pdfPath, int editedPage, QString* errorOut) {
    PdfInfo info = PdfBridge::instance().inspect(pdfPath);
    if (!info.ok) {
        if (errorOut) *errorOut = info.error;
        return false;
    }
    const bool samePageCount = (canvas_->pageCount() == info.pageCount && thumbs_->count() == info.pageCount);
    preparing_ = false;
    renderPdfPath_ = pdfPath;
    canvas_->setDocument(renderPdfPath_, info);
    if (samePageCount && editedPage >= 0 && editedPage < info.pageCount) {
        if (auto* item = thumbs_->item(editedPage)) {
            const QSizeF sz = canvas_->pageSize(editedPage);
            const double aspect = (sz.width() > 1.0) ? (sz.height() / sz.width()) : 1.414;
            item->setData(Qt::UserRole + 1, aspect);
        }
        ++thumbGen_;
        if (thumbGenToken_) {
            thumbGenToken_->store(thumbGen_, std::memory_order_relaxed);
        }
        for (int i = 0; i < thumbs_->count(); ++i) {
            auto* item = thumbs_->item(i);
            const QImage existing = item ? item->data(Qt::UserRole).value<QImage>() : QImage();
            if (i == editedPage || existing.isNull()) {
                requestedThumbs_.remove(i);
            }
        }
        requestVisibleThumbnails();
    } else {
        populateThumbnails();
        startOutlineLoad();
    }
    startFormWidgetLoad();
    emit tabUpdated();
    return true;
}

bool ReaderTab::startHwpxConversion(const QString& hwpxPath, QString* errorOut) {
    const QString label = hancomLabel_.isEmpty() ? QStringLiteral("HWPX") : hancomLabel_;
    const QString nativeDir = resolveNativeBinDir();
    const QString rhwp = QDir(nativeDir).filePath(QStringLiteral("rhwp.exe"));
    if (!QFileInfo::exists(rhwp)) {
        if (errorOut) {
            *errorOut = QStringLiteral("%1 문서 변환기를 찾을 수 없습니다.").arg(label);
        }
        return false;
    }

    hwpxTempDir_ = std::make_unique<QTemporaryDir>(QDir::tempPath() + QStringLiteral("/leaflet-qt-hwpx-XXXXXX"));
    if (!hwpxTempDir_->isValid()) {
        if (errorOut) *errorOut = QStringLiteral("임시 폴더를 만들 수 없습니다.");
        return false;
    }

    const QString outPdf = QDir(hwpxTempDir_->path()).filePath(QStringLiteral("preview.pdf"));
    preparing_ = true;

    rhwpProcess_ = new QProcess(this);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("RHWP_WEBFONT_OFFLINE"), QStringLiteral("1"));
    rhwpProcess_->setProcessEnvironment(env);
    connect(rhwpProcess_, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, [this, outPdf, label](int exitCode, QProcess::ExitStatus status) {
        preparing_ = false;
        if (status != QProcess::NormalExit || exitCode != 0 || !QFileInfo::exists(outPdf)) {
            const QString err = QString::fromUtf8(rhwpProcess_->readAllStandardError()).trimmed();
            emit openFailed(err.isEmpty() ? QStringLiteral("%1 미리보기를 변환하지 못했습니다.").arg(label) : err);
            emit tabUpdated();
            return;
        }
        QString err;
        if (!openPdfInternal(outPdf, &err)) {
            emit openFailed(err.isEmpty() ? QStringLiteral("변환된 %1 문서를 열지 못했습니다.").arg(label) : err);
            emit tabUpdated();
        } else if (hwpxSavedView_.valid) {
            applyViewState(hwpxSavedView_);
            hwpxSavedView_.valid = false;
        }
    });
    connect(rhwpProcess_, &QProcess::errorOccurred, this, [this, label](QProcess::ProcessError err) {
        if (err == QProcess::FailedToStart) {
            preparing_ = false;
            emit openFailed(QStringLiteral("%1 변환기 실행에 실패했습니다.").arg(label));
            emit tabUpdated();
        }
    });

    rhwpProcess_->start(rhwp, {
        QStringLiteral("export-pdf"),
        QDir::toNativeSeparators(hwpxPath),
        QStringLiteral("-o"),
        QDir::toNativeSeparators(outPdf),
        QStringLiteral("--fallback-mono"),
        QStringLiteral("Malgun Gothic"),
    });
    emit tabUpdated();
    return true;
}

void ReaderTab::populateThumbnails() {
    ++thumbGen_;
    if (thumbGenToken_) {
        thumbGenToken_->store(thumbGen_, std::memory_order_relaxed);
    }
    requestedThumbs_.clear();
    thumbs_->setViewportMarker(-1, QRectF());
    thumbs_->blockSignals(true);
    thumbs_->clear();
    if (pageList_) {
        pageList_->blockSignals(true);
        pageList_->clear();
    }
    const int n = canvas_->pageCount();
    for (int i = 0; i < n; ++i) {
        auto* item = new QListWidgetItem(QString::number(i + 1));
        const QSizeF sz = canvas_->pageSize(i);
        const double aspect = (sz.width() > 1.0) ? (sz.height() / sz.width()) : 1.414;
        item->setData(Qt::UserRole + 1, aspect);
        thumbs_->addItem(item);
        if (pageList_) {
            pageList_->addItem(QStringLiteral("%1 페이지").arg(i + 1));
        }
    }
    if (n > 0 && !seededPage0Thumb_.isNull()) {
        if (auto* item0 = thumbs_->item(0)) {
            item0->setData(Qt::UserRole, seededPage0Thumb_);
        }
        requestedThumbs_.insert(0);
        seededPage0Thumb_ = QImage();
    }
    if (n > 0) thumbs_->setCurrentRow(0);
    if (pageList_) {
        if (n > 0) pageList_->setCurrentRow(0);
        pageList_->blockSignals(false);
    }
    thumbs_->updateItemSizes();
    thumbs_->blockSignals(false);
    requestVisibleThumbnails();
}

void ReaderTab::requestVisibleThumbnails() {
    const int n = canvas_->pageCount();
    if (n <= 0 || renderPdfPath_.isEmpty() || !isVisible() ||
        !sidebarContainer_->isVisible() || sidebarMode_ != QStringLiteral("thumbnails")) {
        return;
    }

    int firstRow = std::max(0, canvas_->currentPage() - 4);
    int lastRow = std::min(n - 1, canvas_->currentPage() + 8);

    if (thumbs_->isVisible() && thumbs_->viewport()->height() > 0) {
        const int cx = std::max(8, thumbs_->viewport()->width() / 2);
        const QModelIndex topIdx = thumbs_->indexAt(QPoint(cx, 8));
        const QModelIndex botIdx = thumbs_->indexAt(QPoint(cx, thumbs_->viewport()->height() - 8));
        if (topIdx.isValid()) {
            firstRow = std::max(0, topIdx.row() - 4);
        }
        if (botIdx.isValid()) {
            lastRow = std::min(n - 1, botIdx.row() + 8);
        } else {
            lastRow = std::min(n - 1, firstRow + 18);
        }
    }

    const int maxDim = std::clamp(
        qRound(std::max(120, thumbs_->viewport()->width()) * devicePixelRatioF()), 240, 640);
    for (int i = firstRow; i <= lastRow; ++i) {
        if (!requestedThumbs_.contains(i)) {
            requestedThumbs_.insert(i);
            QPointer<ReaderTab> tab(this);
            auto token = thumbGenToken_;
            const int gen = thumbGen_;
            RasterWorkerPool::instance().enqueueRenderBgra(
                2,
                QStringLiteral("썸네일 · p.%1").arg(i + 1),
                renderPdfPath_,
                i,
                0.8f,
                maxDim,
                false,
                [token, gen]() { return !token || token->load(std::memory_order_relaxed) != gen; },
                [tab, token, gen, i](QImage img) {
                    if (img.isNull() || !token || token->load(std::memory_order_relaxed) != gen) return;
                    QMetaObject::invokeMethod(
                        qApp,
                        [tab, gen, i, img = std::move(img)]() {
                            if (tab) {
                                tab->applyThumbnail(gen, i, img);
                            }
                        },
                        Qt::QueuedConnection);
                });
        }
    }
}

void ReaderTab::applyThumbnail(int gen, int page, const QImage& image) {
    if (gen != thumbGen_ || page < 0 || page >= thumbs_->count() || image.isNull()) {
        return;
    }
    if (auto* item = thumbs_->item(page)) {
        item->setData(Qt::UserRole, image);
        thumbs_->viewport()->update(thumbs_->visualItemRect(item));
    }
}

void ReaderTab::startOutlineLoad() {
    ++outlineGen_;
    outlineTree_->clear();
    if (renderPdfPath_.isEmpty()) return;
    QThreadPool::globalInstance()->start(
        new OutlineTask(QPointer<ReaderTab>(this), outlineGen_, renderPdfPath_));
}

void ReaderTab::applyOutline(int gen, const QVector<PdfOutlineItem>& items) {
    if (gen != outlineGen_) return;
    outlineTree_->clear();
    if (items.isEmpty()) {
        auto* empty = new QTreeWidgetItem(outlineTree_);
        empty->setText(0, QStringLiteral("(목차 없음)"));
        empty->setData(0, Qt::UserRole, -1);
        empty->setDisabled(true);
        return;
    }

    std::stack<std::pair<int, QTreeWidgetItem*>> parents;
    int flatIndex = 0;
    for (const PdfOutlineItem& item : items) {
        while (!parents.empty() && parents.top().first >= item.level) {
            parents.pop();
        }
        QTreeWidgetItem* node = parents.empty()
                                    ? new QTreeWidgetItem(outlineTree_)
                                    : new QTreeWidgetItem(parents.top().second);
        node->setText(0, item.title.isEmpty() ? trKo("(제목 없음)") : item.title);
        node->setData(0, Qt::UserRole, item.page);
        node->setData(0, Qt::UserRole + 1, flatIndex);
        node->setData(0, Qt::UserRole + 2, item.level);
        if (item.page >= 0) {
            node->setToolTip(0, QStringLiteral("%1쪽").arg(item.page + 1));
        }
        parents.push({item.level, node});
        ++flatIndex;
    }
    outlineTree_->expandToDepth(0);
}

bool ReaderTab::applyInPlaceEdit(
    const QJsonArray& ops, const QString& successStatus, bool reloadDocument) {
    if (renderPdfPath_.isEmpty() || ops.isEmpty()) return false;
    if (isHwpx_) {
        QMessageBox::information(this, QStringLiteral("Leaflet"),
                                 QStringLiteral("한글 문서는 주석이나 책갈피를 직접 저장할 수 없습니다."));
        return false;
    }
    if (PdfBridge::instance().isEncrypted(renderPdfPath_)) {
        QMessageBox::information(this, QStringLiteral("Leaflet"),
                                 QStringLiteral("암호화된 문서는 현재 주석이나 책갈피를 직접 저장할 수 없습니다."));
        return false;
    }

    const ReadingPosition savedPos = captureViewState();
    QProcess proc;
    const QString bundled = QCoreApplication::applicationDirPath() + QStringLiteral("/leaflet-editor.exe");
    QString program = bundled;
    QStringList args;
    if (!QFile::exists(program)) {
        program = qEnvironmentVariable("LEAFLET_PYTHON_EXE", QStringLiteral("python"));
        const QString repoRoot = qEnvironmentVariable("LEAFLET_REPO_ROOT");
        if (!repoRoot.isEmpty()) proc.setWorkingDirectory(repoRoot);
        args << QStringLiteral("-m") << QStringLiteral("pdfeditor.native_editor_worker");
    }
    QApplication::setOverrideCursor(Qt::BusyCursor);
    proc.start(program, args);
    if (!proc.waitForStarted(5000)) {
        QApplication::restoreOverrideCursor();
        QMessageBox::warning(this, QStringLiteral("Leaflet"),
                             QStringLiteral("문서 저장 작업을 시작할 수 없습니다."));
        return false;
    }
    const QJsonObject req{
        {QStringLiteral("source"), renderPdfPath_},
        {QStringLiteral("in_place"), true},
        {QStringLiteral("operations"), ops},
    };
    proc.write(QJsonDocument(req).toJson(QJsonDocument::Compact));
    proc.closeWriteChannel();
    const bool finished = proc.waitForFinished(30000);
    QApplication::restoreOverrideCursor();
    if (!finished) {
        proc.kill();
        QMessageBox::warning(this, QStringLiteral("Leaflet"),
                             QStringLiteral("문서 저장 시간이 초과되었습니다."));
        return false;
    }
    const QJsonObject reply = QJsonDocument::fromJson(proc.readAllStandardOutput()).object();
    if (proc.exitCode() != 0 || proc.exitStatus() != QProcess::NormalExit ||
        reply.isEmpty() || reply.contains(QStringLiteral("error"))) {
        QMessageBox::warning(this, QStringLiteral("Leaflet"),
                             reply.value(QStringLiteral("error")).toString(QStringLiteral("문서 저장에 실패했습니다.")));
        return false;
    }

    if (reloadDocument) {
        QString err;
        if (openPdfInternal(renderPdfPath_, &err)) {
            applyViewState(savedPos);
        }
    } else {
        startOutlineLoad();
    }
    emit canvas_->statusMessage(successStatus);
    emit tabUpdated();
    return true;
}

void ReaderTab::highlightSelection() {
    if (!canvas_ || !canvas_->hasDocument()) return;
    const int page = canvas_->selectionPage();
    const QVector<QRectF> rects = canvas_->selectionRects();
    if (page < 0 || rects.isEmpty()) {
        emit canvas_->statusMessage(QStringLiteral("하이라이트할 텍스트를 먼저 선택하세요."));
        return;
    }
    QJsonArray jsonRects;
    for (const QRectF& r : rects) {
        jsonRects.append(QJsonArray{r.left(), r.top(), r.right(), r.bottom()});
    }
    QJsonObject op{
        {QStringLiteral("action"), QStringLiteral("highlight")},
        {QStringLiteral("page"), page},
        {QStringLiteral("rects"), jsonRects},
    };
    if (applyReaderAnnotationOp(op, QStringLiteral("하이라이트를 추가했습니다 (Ctrl+S로 저장)."))) {
        canvas_->clearSelection();
    }
}

void ReaderTab::startNotePlacement() {
    if (!canvas_ || !canvas_->hasDocument()) return;
    canvas_->setNotePlacementMode(!canvas_->isNotePlacementMode());
}

void ReaderTab::startSignaturePlacement() {
    if (!canvas_ || !canvas_->hasDocument() || renderPdfPath_.isEmpty()) return;
    if (isHwpx_) {
        QMessageBox::information(this, QStringLiteral("Leaflet"),
                                 QStringLiteral("한글 문서는 서명이나 도장을 직접 삽입할 수 없습니다."));
        return;
    }
    if (PdfBridge::instance().isEncrypted(renderPdfPath_)) {
        QMessageBox::information(this, QStringLiteral("Leaflet"),
                                 QStringLiteral("암호화된 문서는 현재 서명이나 도장을 직접 삽입할 수 없습니다."));
        return;
    }
    SignatureResult res;
    if (!showSignatureDialog(this, canvas_->isDarkTheme(), &res)) return;
    pendingStamp_ = res;
    hasPendingStamp_ = true;
    canvas_->setStampPreview(res.image, res.opacity);
    canvas_->setEditOverlayMode(Dx12Canvas::EditOverlayMode::PlaceStamp);
    updateInfoBanner();
}

void ReaderTab::setFormHighlightEnabled(bool enabled) {
    if (canvas_) canvas_->setFormHighlightEnabled(enabled);
    if (infoBannerToggleBtn_) {
        infoBannerToggleBtn_->blockSignals(true);
        infoBannerToggleBtn_->setChecked(enabled);
        infoBannerToggleBtn_->blockSignals(false);
    }
}

bool ReaderTab::isFormHighlightEnabled() const {
    return canvas_ && canvas_->isFormHighlightEnabled();
}

void ReaderTab::updateInfoBanner() {
    if (!infoBanner_ || !infoBannerLabel_ || !infoBannerToggleBtn_ || !infoBannerCloseBtn_) return;
    if (embeddedInEditor_) {
        infoBanner_->setVisible(false);
        return;
    }
    if (canvas_ && canvas_->editOverlayMode() == Dx12Canvas::EditOverlayMode::PlaceStamp) {
        infoBannerLabel_->setText(
            QStringLiteral("서명/도장 배치 모드 · 원하는 위치를 클릭하거나 드래그해 크기를 정하세요 (ESC로 취소)"));
        infoBannerToggleBtn_->setVisible(false);
        infoBannerCloseBtn_->setText(trKo("취소"));
        infoBanner_->setVisible(true);
        return;
    }
    if (formWidgetCount_ > 0 && !formBannerDismissed_) {
        if (formEditable_) {
            infoBannerLabel_->setText(
                QStringLiteral("입력 가능한 양식 필드 %1개 · 필드를 클릭해 바로 입력하고 저장할 수 있습니다")
                    .arg(formWidgetCount_));
        } else {
            infoBannerLabel_->setText(
                QStringLiteral("양식 필드 %1개 · 이 문서는 보안 또는 권한 제한으로 읽기 전용입니다")
                    .arg(formWidgetCount_));
        }
        infoBannerToggleBtn_->setVisible(true);
        infoBannerToggleBtn_->blockSignals(true);
        infoBannerToggleBtn_->setChecked(canvas_ && canvas_->isFormHighlightEnabled());
        infoBannerToggleBtn_->blockSignals(false);
        infoBannerCloseBtn_->setText(trKo("닫기"));
        infoBanner_->setVisible(true);
        return;
    }
    infoBanner_->setVisible(false);
}

void ReaderTab::startFormWidgetLoad() {
    if (!canvas_ || renderPdfPath_.isEmpty() || isHwpx_) {
        formWidgetCount_ = 0;
        formEditable_ = false;
        if (canvas_) canvas_->clearFormWidgets();
        updateInfoBanner();
        return;
    }
    const QString path = renderPdfPath_;
    const int gen = ++formGen_;
    if (formGenToken_) formGenToken_->store(gen, std::memory_order_relaxed);
    QPointer<ReaderTab> safeThis(this);
    const auto token = formGenToken_;
    QString program;
    QStringList args;
    QString workDir;
    resolveEditorWorkerCommand(program, args, workDir);

    QThreadPool::globalInstance()->start([safeThis, token, gen, path, program, args, workDir]() {
        if (!token || token->load(std::memory_order_relaxed) != gen) return;
        QProcess proc;
        if (!workDir.isEmpty()) proc.setWorkingDirectory(workDir);
        proc.start(program, args);
        if (!proc.waitForStarted(5000)) return;
        const QJsonObject req{
            {QStringLiteral("tool"), QStringLiteral("inspect_widgets")},
            {QStringLiteral("source"), path},
            {QStringLiteral("page"), -1},
        };
        proc.write(QJsonDocument(req).toJson(QJsonDocument::Compact));
        proc.closeWriteChannel();
        if (!proc.waitForFinished(15000)) {
            proc.kill();
            return;
        }
        if (!token || token->load(std::memory_order_relaxed) != gen) return;
        if (proc.exitCode() != 0 || proc.exitStatus() != QProcess::NormalExit) return;
        const QJsonObject reply = QJsonDocument::fromJson(proc.readAllStandardOutput()).object();
        const QVector<PdfFormWidget> widgets = parseFormWidgetsJson(reply.value(QStringLiteral("widgets")).toArray());
        const bool editable = reply.value(QStringLiteral("editable")).toBool(false);
        QMetaObject::invokeMethod(safeThis.data(), [safeThis, gen, widgets, editable]() {
            if (safeThis) safeThis->applyFormWidgets(gen, widgets, editable);
        }, Qt::QueuedConnection);
    });
}

void ReaderTab::applyFormWidgets(int gen, const QVector<PdfFormWidget>& widgets, bool editable) {
    if (gen != formGen_) return;
    formWidgetCount_ = static_cast<int>(widgets.size());
    formEditable_ = editable;
    if (canvas_) {
        canvas_->setFormWidgets(widgets, editable);
    }
    updateInfoBanner();
    emit tabUpdated();
}

void ReaderTab::openAnnotationManager() {
    if (!canvas_ || !canvas_->hasDocument() || renderPdfPath_.isEmpty()) return;
    showAnnotationManagerDialog(
        this,
        renderPdfPath_,
        canvas_->pageCount(),
        [this](int pageIndex, const QRectF& rect) {
            goToPageWithHistory(pageIndex);
            canvas_->setActiveAnnotationHighlight(pageIndex, rect);
        },
        [this](const QJsonArray& ops, const QString& msg) {
            canvas_->clearActiveAnnotationHighlight();
            if (ops.isEmpty()) return;
            for (const auto& ov : ops) {
                applyReaderAnnotationOp(ov.toObject(), msg);
            }
        });
    canvas_->clearActiveAnnotationHighlight();
}

QString ReaderTab::annotationSidecarPath() const {
    return displayPath_.isEmpty() ? QString() : (displayPath_ + QStringLiteral(".spdf-annotations.json"));
}

QString ReaderTab::sha256FileHex(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    while (!f.atEnd()) {
        const QByteArray chunk = f.read(1048576);
        if (chunk.isEmpty()) break;
        hash.addData(chunk);
    }
    return QString::fromLatin1(hash.result().toHex());
}

bool ReaderTab::saveAnnotationSidecar(QString* errorOut) {
    const QString sidecar = annotationSidecarPath();
    if (sidecar.isEmpty() || displayPath_.isEmpty() || isHwpx_) {
        if (errorOut) *errorOut = QStringLiteral("사이드카 경로를 결정할 수 없습니다.");
        return false;
    }
    const QString srcHash = sha256FileHex(displayPath_);
    if (srcHash.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("원본 PDF 해시를 계산할 수 없습니다.");
        return false;
    }
    QJsonArray ops;
    for (int i = 0; i < annotCursor_ && i < annotHistory_.size(); ++i) {
        ops.append(annotHistory_.at(i));
    }
    const QJsonObject payload{
        {QStringLiteral("format"), QStringLiteral("spdf-annotations")},
        {QStringLiteral("version"), 1},
        {QStringLiteral("source_sha256"), srcHash},
        {QStringLiteral("operations"), ops},
    };
    const QByteArray bytes = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    if (bytes.size() > 16 * 1024 * 1024) {
        if (errorOut) *errorOut = QStringLiteral("주석 사이드카 파일 크기가 제한을 초과했습니다.");
        return false;
    }
    QSaveFile dst(sidecar);
    if (!dst.open(QIODevice::WriteOnly)) {
        if (errorOut) *errorOut = dst.errorString();
        return false;
    }
    if (dst.write(bytes) != bytes.size() || !dst.commit()) {
        if (errorOut) *errorOut = dst.errorString();
        return false;
    }
    return true;
}

bool ReaderTab::tryLoadAnnotationSidecar() {
    const QString sidecar = annotationSidecarPath();
    if (sidecar.isEmpty() || !QFileInfo::exists(sidecar) || isHwpx_) return false;
    if (PdfBridge::instance().isEncrypted(displayPath_)) return false;
    QFile f(sidecar);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QByteArray raw = f.read(16 * 1024 * 1024 + 1);
    if (raw.size() > 16 * 1024 * 1024) return false;
    QJsonParseError perr{};
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &perr);
    if (perr.error != QJsonParseError::NoError || !doc.isObject()) return false;
    const QJsonObject obj = doc.object();
    if (obj.value(QStringLiteral("format")).toString() != QLatin1String("spdf-annotations") ||
        obj.value(QStringLiteral("version")).toInt() != 1) {
        return false;
    }
    const QString expectedHash = sha256FileHex(displayPath_);
    if (expectedHash.isEmpty() ||
        obj.value(QStringLiteral("source_sha256")).toString() != expectedHash) {
        return false;
    }
    const QJsonArray ops = obj.value(QStringLiteral("operations")).toArray();
    if (ops.isEmpty()) return false;

    annotTmpDir_ = std::make_unique<QTemporaryDir>();
    if (!annotTmpDir_->isValid()) return false;
    annotSourceCopy_ = annotTmpDir_->filePath(QStringLiteral("base.pdf"));
    if (!QFile::copy(displayPath_, annotSourceCopy_)) {
        annotTmpDir_.reset();
        return false;
    }
    const QString outPdf = annotTmpDir_->filePath(QStringLiteral("annot_%1.pdf").arg(++annotRev_));
    QJsonObject reply;
    QString err;
    if (!runEditorWorkerSync(
            this,
            QJsonObject{
                {QStringLiteral("source"), annotSourceCopy_},
                {QStringLiteral("operations"), ops},
                {QStringLiteral("output"), outPdf},
            },
            &reply, &err, 30000)) {
        annotTmpDir_.reset();
        return false;
    }
    QString reloadErr;
    if (!reloadEditedPdf(outPdf, -1, &reloadErr)) {
        annotTmpDir_.reset();
        return false;
    }
    annotHistory_ = ops;
    annotCursor_ = static_cast<int>(ops.size());
    annotSavedCursor_ = annotCursor_;
    annotWorkingPdf_ = outPdf;
    annotSidecarLoaded_ = true;
    return true;
}

bool ReaderTab::discardReaderAnnotations() {
    const ReadingPosition savedPos = captureViewState();
    annotTmpDir_.reset();
    annotSourceCopy_.clear();
    annotWorkingPdf_.clear();
    annotHistory_ = QJsonArray{};
    annotCursor_ = 0;
    annotSavedCursor_ = 0;
    annotSidecarLoaded_ = false;
    if (!isHwpx_ && !displayPath_.isEmpty()) {
        QString err;
        if (openPdfInternal(displayPath_, &err)) {
            applyViewState(savedPos);
        }
    }
    emit tabUpdated();
    return true;
}

bool ReaderTab::applyReaderAnnotationOp(const QJsonObject& op, const QString& successStatus) {
    if (renderPdfPath_.isEmpty() || op.isEmpty()) return false;
    if (isHwpx_) {
        QMessageBox::information(this, QStringLiteral("Leaflet"),
                                 QStringLiteral("한글 문서는 PDF 주석을 직접 추가할 수 없습니다."));
        return false;
    }
    if (PdfBridge::instance().isEncrypted(renderPdfPath_)) {
        QMessageBox::information(this, QStringLiteral("Leaflet"),
                                 QStringLiteral("암호화된 문서는 현재 주석을 추가할 수 없습니다."));
        return false;
    }
    if (!annotTmpDir_ || !annotTmpDir_->isValid()) {
        annotTmpDir_ = std::make_unique<QTemporaryDir>();
        if (!annotTmpDir_->isValid()) {
            QMessageBox::warning(this, QStringLiteral("Leaflet"),
                                 QStringLiteral("주석 임시 폴더를 만들 수 없습니다."));
            return false;
        }
        annotSourceCopy_ = annotTmpDir_->filePath(QStringLiteral("base.pdf"));
        if (!QFile::copy(renderPdfPath_, annotSourceCopy_)) {
            annotTmpDir_.reset();
            QMessageBox::warning(this, QStringLiteral("Leaflet"),
                                 QStringLiteral("주석 작업 사본을 만들 수 없습니다."));
            return false;
        }
        annotWorkingPdf_ = annotSourceCopy_;
        annotHistory_ = QJsonArray{};
        annotCursor_ = 0;
        annotSavedCursor_ = 0;
    }
    QJsonArray nextOps;
    for (int i = 0; i < annotCursor_ && i < annotHistory_.size(); ++i) {
        nextOps.append(annotHistory_.at(i));
    }
    nextOps.append(op);
    const QString outPdf = annotTmpDir_->filePath(QStringLiteral("annot_%1.pdf").arg(++annotRev_));
    QJsonObject reply;
    QString err;
    if (!runEditorWorkerSync(
            this,
            QJsonObject{
                {QStringLiteral("source"), annotSourceCopy_},
                {QStringLiteral("operations"), nextOps},
                {QStringLiteral("output"), outPdf},
            },
            &reply, &err, 30000)) {
        QMessageBox::warning(this, QStringLiteral("Leaflet"),
                             err.isEmpty() ? QStringLiteral("주석 적용에 실패했습니다.") : err);
        return false;
    }
    const ReadingPosition savedPos = captureViewState();
    QString reloadErr;
    if (!reloadEditedPdf(outPdf, op.value(QStringLiteral("page")).toInt(-1), &reloadErr)) {
        QFile::remove(outPdf);
        QMessageBox::warning(this, QStringLiteral("Leaflet"), reloadErr);
        return false;
    }
    applyViewState(savedPos);
    annotHistory_ = nextOps;
    annotCursor_ = static_cast<int>(annotHistory_.size());
    annotWorkingPdf_ = outPdf;
    if (annotSidecarMode_) {
        QString sidecarErr;
        if (saveAnnotationSidecar(&sidecarErr)) {
            annotSavedCursor_ = annotCursor_;
            emit canvas_->statusMessage(trKo("주석을 사이드카 파일에 자동 저장했습니다."));
        } else {
            QMessageBox::warning(this, trKo("주석 저장 실패"), sidecarErr);
        }
    } else {
        emit canvas_->statusMessage(successStatus);
    }
    emit tabUpdated();
    return true;
}

bool ReaderTab::undoReaderAnnotation() {
    if (!canUndoReaderAnnotation() || !annotTmpDir_ || annotSourceCopy_.isEmpty()) return false;
    const int nextCursor = annotCursor_ - 1;
    QString targetPdf = annotSourceCopy_;
    if (nextCursor > 0) {
        QJsonArray ops;
        for (int i = 0; i < nextCursor; ++i) ops.append(annotHistory_.at(i));
        targetPdf = annotTmpDir_->filePath(QStringLiteral("annot_%1.pdf").arg(++annotRev_));
        QJsonObject reply;
        QString err;
        if (!runEditorWorkerSync(
                this,
                QJsonObject{
                    {QStringLiteral("source"), annotSourceCopy_},
                    {QStringLiteral("operations"), ops},
                    {QStringLiteral("output"), targetPdf},
                },
                &reply, &err, 30000)) {
            QMessageBox::warning(this, QStringLiteral("Leaflet"), err);
            return false;
        }
    }
    const ReadingPosition savedPos = captureViewState();
    QString reloadErr;
    if (!reloadEditedPdf(targetPdf, -1, &reloadErr)) return false;
    applyViewState(savedPos);
    annotCursor_ = nextCursor;
    annotWorkingPdf_ = targetPdf;
    if (annotSidecarMode_) {
        QString sidecarErr;
        if (saveAnnotationSidecar(&sidecarErr)) {
            annotSavedCursor_ = annotCursor_;
        } else {
            QMessageBox::warning(this, trKo("주석 저장 실패"), sidecarErr);
        }
    }
    emit canvas_->statusMessage(trKo("주석 작업을 실행 취소했습니다."));
    emit tabUpdated();
    return true;
}

bool ReaderTab::redoReaderAnnotation() {
    if (!canRedoReaderAnnotation() || !annotTmpDir_ || annotSourceCopy_.isEmpty()) return false;
    const int nextCursor = annotCursor_ + 1;
    QJsonArray ops;
    for (int i = 0; i < nextCursor; ++i) ops.append(annotHistory_.at(i));
    const QString targetPdf = annotTmpDir_->filePath(QStringLiteral("annot_%1.pdf").arg(++annotRev_));
    QJsonObject reply;
    QString err;
    if (!runEditorWorkerSync(
            this,
            QJsonObject{
                {QStringLiteral("source"), annotSourceCopy_},
                {QStringLiteral("operations"), ops},
                {QStringLiteral("output"), targetPdf},
            },
            &reply, &err, 30000)) {
        QMessageBox::warning(this, QStringLiteral("Leaflet"), err);
        return false;
    }
    const ReadingPosition savedPos = captureViewState();
    QString reloadErr;
    if (!reloadEditedPdf(targetPdf, -1, &reloadErr)) return false;
    applyViewState(savedPos);
    annotCursor_ = nextCursor;
    annotWorkingPdf_ = targetPdf;
    if (annotSidecarMode_) {
        QString sidecarErr;
        if (saveAnnotationSidecar(&sidecarErr)) {
            annotSavedCursor_ = annotCursor_;
        } else {
            QMessageBox::warning(this, trKo("주석 저장 실패"), sidecarErr);
        }
    }
    emit canvas_->statusMessage(trKo("주석 작업을 다시 실행했습니다."));
    emit tabUpdated();
    return true;
}

bool ReaderTab::saveReaderAnnotations() {
    if (!hasUnsavedAnnotations() || annotWorkingPdf_.isEmpty() || displayPath_.isEmpty()) return true;
    QFile src(annotWorkingPdf_);
    QSaveFile dst(displayPath_);
    if (!src.open(QIODevice::ReadOnly) || !dst.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(this, trKo("저장 실패"), QStringLiteral("원본 파일을 열 수 없습니다."));
        return false;
    }
    while (!src.atEnd()) {
        const QByteArray chunk = src.read(1048576);
        if (chunk.isEmpty() || dst.write(chunk) != chunk.size()) {
            QMessageBox::warning(this, trKo("저장 실패"), dst.errorString());
            return false;
        }
    }
    if (!dst.commit()) {
        QMessageBox::warning(this, trKo("저장 실패"), dst.errorString());
        return false;
    }
    annotSavedCursor_ = annotCursor_;
    emit canvas_->statusMessage(QStringLiteral("주석 변경 사항을 저장했습니다."));
    emit tabUpdated();
    return true;
}

bool ReaderTab::saveReaderAnnotationsAs() {
    if (annotWorkingPdf_.isEmpty()) return false;
    const QString dest = QFileDialog::getSaveFileName(
        this, QStringLiteral("주석 사본을 다른 이름으로 저장"), displayPath_, QStringLiteral("PDF (*.pdf)"));
    if (dest.isEmpty()) return false;
    QFile src(annotWorkingPdf_);
    QSaveFile dst(dest);
    if (!src.open(QIODevice::ReadOnly) || !dst.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(this, trKo("저장 실패"), QStringLiteral("대상 파일을 열 수 없습니다."));
        return false;
    }
    while (!src.atEnd()) {
        const QByteArray chunk = src.read(1048576);
        if (chunk.isEmpty() || dst.write(chunk) != chunk.size()) {
            QMessageBox::warning(this, trKo("저장 실패"), dst.errorString());
            return false;
        }
    }
    if (!dst.commit()) {
        QMessageBox::warning(this, trKo("저장 실패"), dst.errorString());
        return false;
    }
    emit canvas_->statusMessage(QStringLiteral("주석 사본을 저장했습니다: %1").arg(QFileInfo(dest).fileName()));
    return true;
}

void ReaderTab::addBookmarkAtCurrentPage() {
    if (!canvas_ || !canvas_->hasDocument()) return;
    const int page = canvas_->currentPage();
    bool ok = false;
    const QString title = QInputDialog::getText(
        this, QStringLiteral("책갈피 추가"), QStringLiteral("제목"),
        QLineEdit::Normal, QStringLiteral("페이지 %1").arg(page + 1), &ok);
    if (!ok || title.trimmed().isEmpty()) return;
    QJsonArray ops;
    ops.append(QJsonObject{
        {QStringLiteral("action"), QStringLiteral("bookmark")},
        {QStringLiteral("page"), page},
        {QStringLiteral("text"), title.trimmed()},
    });
    applyInPlaceEdit(ops, QStringLiteral("책갈피를 추가했습니다."), false);
}

void ReaderTab::importBookmarksFromTxt() {
    if (!canvas_ || !canvas_->hasDocument()) return;
    const QString file = QFileDialog::getOpenFileName(
        this, QStringLiteral("TXT에서 책갈피 가져오기"), QString(), QStringLiteral("텍스트 파일 (*.txt);;모든 파일 (*)"));
    if (file.isEmpty()) return;
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QMessageBox::warning(this, QStringLiteral("책갈피 가져오기"), trKo("파일을 열 수 없습니다."));
        return;
    }
    const int maxPage = canvas_->pageCount();
    QJsonArray entries;
    QTextStream in(&f);
    const QRegularExpression re(QStringLiteral(R"(^(\s*)(.+?)[\t ]+(\d+)\s*$)"));
    while (!in.atEnd()) {
        const QString line = in.readLine();
        if (line.trimmed().isEmpty()) continue;
        const auto m = re.match(line);
        if (!m.hasMatch()) continue;
        const QString indent = m.captured(1);
        int level = 1;
        for (QChar ch : indent) {
            level += (ch == QLatin1Char('\t')) ? 1 : 0;
        }
        if (level == 1 && indent.size() >= 2) {
            level = 1 + indent.size() / 2;
        }
        const QString title = m.captured(2).trimmed();
        const int page1 = m.captured(3).toInt();
        if (title.isEmpty() || page1 < 1 || page1 > maxPage) continue;
        entries.append(QJsonArray{std::clamp(level, 1, 8), title, page1});
    }
    if (entries.isEmpty()) {
        QMessageBox::information(this, QStringLiteral("책갈피 가져오기"),
                                 QStringLiteral("가져올 수 있는 책갈피 항목이 없습니다. ('제목<탭>페이지' 형식)"));
        return;
    }
    if (QMessageBox::question(
            this, QStringLiteral("책갈피 가져오기"),
            QStringLiteral("책갈피 %1개로 기존 책갈피를 교체할까요?").arg(entries.size())) != QMessageBox::Yes) {
        return;
    }
    QJsonArray ops;
    ops.append(QJsonObject{
        {QStringLiteral("action"), QStringLiteral("replace_bookmarks")},
        {QStringLiteral("entries"), entries},
    });
    applyInPlaceEdit(ops, QStringLiteral("책갈피 %1개를 가져왔습니다.").arg(entries.size()), false);
}

void ReaderTab::onOutlineContextMenu(const QPoint& pos) {
    if (!canvas_ || !canvas_->hasDocument()) return;
    QTreeWidgetItem* item = outlineTree_->itemAt(pos);
    const bool validItem = item && !item->isDisabled() && item->data(0, Qt::UserRole + 1).isValid();
    const int idx = validItem ? item->data(0, Qt::UserRole + 1).toInt() : -1;

    // Count total valid flat bookmark items.
    int totalCount = 0;
    QList<QTreeWidgetItem*> stack;
    for (int i = 0; i < outlineTree_->topLevelItemCount(); ++i) {
        stack.append(outlineTree_->topLevelItem(i));
    }
    while (!stack.isEmpty()) {
        QTreeWidgetItem* cur = stack.takeFirst();
        if (!cur->isDisabled() && cur->data(0, Qt::UserRole + 1).isValid()) {
            ++totalCount;
        }
        for (int c = 0; c < cur->childCount(); ++c) {
            stack.append(cur->child(c));
        }
    }

    QMenu menu(outlineTree_);
    connect(menu.addAction(QStringLiteral("현재 페이지 책갈피 추가 (Ctrl+B)")),
            &QAction::triggered, this, &ReaderTab::addBookmarkAtCurrentPage);
    if (validItem) {
        menu.addSeparator();
        connect(menu.addAction(QStringLiteral("이름 바꾸기...")), &QAction::triggered, this, [this, item, idx]() {
            bool ok = false;
            const QString cur = item->text(0);
            const QString next = QInputDialog::getText(
                this, QStringLiteral("책갈피 이름 바꾸기"), QStringLiteral("새 이름"), QLineEdit::Normal, cur, &ok);
            if (!ok || next.trimmed().isEmpty() || next.trimmed() == cur) return;
            QJsonArray ops;
            ops.append(QJsonObject{
                {QStringLiteral("action"), QStringLiteral("rename_bookmark")},
                {QStringLiteral("index"), idx},
                {QStringLiteral("title"), next.trimmed()},
            });
            applyInPlaceEdit(ops, QStringLiteral("책갈피 이름을 변경했습니다."), false);
        });
        QAction* upAct = menu.addAction(QStringLiteral("위로 이동"));
        upAct->setEnabled(idx > 0);
        connect(upAct, &QAction::triggered, this, [this, idx, totalCount]() {
            QJsonArray order;
            for (int i = 0; i < totalCount; ++i) order.append(i);
            order[idx - 1] = idx;
            order[idx] = idx - 1;
            QJsonArray ops;
            ops.append(QJsonObject{
                {QStringLiteral("action"), QStringLiteral("reorder_bookmarks")},
                {QStringLiteral("order"), order},
            });
            applyInPlaceEdit(ops, QStringLiteral("책갈피 순서를 변경했습니다."), false);
        });
        QAction* downAct = menu.addAction(QStringLiteral("아래로 이동"));
        downAct->setEnabled(idx + 1 < totalCount);
        connect(downAct, &QAction::triggered, this, [this, idx, totalCount]() {
            QJsonArray order;
            for (int i = 0; i < totalCount; ++i) order.append(i);
            order[idx] = idx + 1;
            order[idx + 1] = idx;
            QJsonArray ops;
            ops.append(QJsonObject{
                {QStringLiteral("action"), QStringLiteral("reorder_bookmarks")},
                {QStringLiteral("order"), order},
            });
            applyInPlaceEdit(ops, QStringLiteral("책갈피 순서를 변경했습니다."), false);
        });
        menu.addSeparator();
        connect(menu.addAction(QStringLiteral("삭제")), &QAction::triggered, this, [this, idx]() {
            QJsonArray ops;
            ops.append(QJsonObject{
                {QStringLiteral("action"), QStringLiteral("delete_bookmark")},
                {QStringLiteral("index"), idx},
            });
            applyInPlaceEdit(ops, QStringLiteral("책갈피를 삭제했습니다."), false);
        });
    }
    menu.addSeparator();
    connect(menu.addAction(QStringLiteral("TXT에서 책갈피 가져오기...")),
            &QAction::triggered, this, &ReaderTab::importBookmarksFromTxt);
    menu.exec(outlineTree_->viewport()->mapToGlobal(pos));
}

void ReaderTab::exportHancomPdf() {
    if (!isHwpx_ || renderPdfPath_.isEmpty() || !QFileInfo::exists(renderPdfPath_)) return;
    const QFileInfo fi(displayPath_);
    const QString suggested = fi.dir().filePath(fi.completeBaseName() + QStringLiteral(".pdf"));
    QString dest = QFileDialog::getSaveFileName(
        this, QStringLiteral("PDF로 내보내기"), suggested, trKo("PDF 파일 (*.pdf)"));
    if (dest.isEmpty()) return;
    if (!dest.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive)) dest += QStringLiteral(".pdf");
    QFile src(renderPdfPath_);
    QSaveFile dst(dest);
    if (!src.open(QIODevice::ReadOnly) || !dst.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(this, QStringLiteral("PDF로 내보내기"), QStringLiteral("파일을 저장할 수 없습니다."));
        return;
    }
    while (!src.atEnd()) {
        const QByteArray chunk = src.read(1048576);
        if (chunk.isEmpty() || dst.write(chunk) != chunk.size()) {
            QMessageBox::warning(this, QStringLiteral("PDF로 내보내기"), QStringLiteral("복사 중 오류가 발생했습니다."));
            return;
        }
    }
    if (!dst.commit()) {
        QMessageBox::warning(this, QStringLiteral("PDF로 내보내기"), dst.errorString());
        return;
    }
    emit canvas_->statusMessage(QStringLiteral("PDF로 내보냈습니다: %1").arg(QFileInfo(dest).fileName()));
}

void ReaderTab::reloadFromDiskPreservingView() {
    if (isHwpx_ || displayPath_.isEmpty()) return;
    const ReadingPosition pos = captureViewState();
    QJsonArray pendingOps;
    const bool hadUnsaved = hasUnsavedAnnotations();
    if (hadUnsaved) {
        for (int i = 0; i < annotCursor_ && i < annotHistory_.size(); ++i) {
            pendingOps.append(annotHistory_.at(i));
        }
    }
    annotTmpDir_.reset();
    annotSourceCopy_.clear();
    annotWorkingPdf_.clear();
    annotHistory_ = QJsonArray{};
    annotCursor_ = 0;
    annotSavedCursor_ = 0;
    annotSidecarLoaded_ = false;
    QString err;
    if (openPdfInternal(displayPath_, &err)) {
        if (hadUnsaved && !pendingOps.isEmpty()) {
            annotTmpDir_ = std::make_unique<QTemporaryDir>();
            if (annotTmpDir_->isValid()) {
                annotSourceCopy_ = annotTmpDir_->filePath(QStringLiteral("base.pdf"));
                if (QFile::copy(displayPath_, annotSourceCopy_)) {
                    const QString outPdf = annotTmpDir_->filePath(QStringLiteral("annot_%1.pdf").arg(++annotRev_));
                    QJsonObject reply;
                    QString rerr;
                    if (runEditorWorkerSync(
                            this,
                            QJsonObject{
                                {QStringLiteral("source"), annotSourceCopy_},
                                {QStringLiteral("operations"), pendingOps},
                                {QStringLiteral("output"), outPdf},
                            },
                            &reply, &rerr, 30000)) {
                        QString reloadErr;
                        if (reloadEditedPdf(outPdf, -1, &reloadErr)) {
                            annotHistory_ = pendingOps;
                            annotCursor_ = static_cast<int>(pendingOps.size());
                            annotSavedCursor_ = 0;
                            annotWorkingPdf_ = outPdf;
                        }
                    }
                }
            }
        }
        applyViewState(pos);
        emit tabUpdated();
    }
}

void ReaderTab::recordHistory(int pageIndex) {
    if (navigatingHistory_ || canvas_->pageCount() <= 0) return;
    const int clamped = std::clamp(pageIndex, 0, canvas_->pageCount() - 1);
    if (navHistoryIdx_ >= 0 && navHistoryIdx_ < navHistory_.size() &&
        navHistory_[navHistoryIdx_] == clamped) {
        return;
    }
    if (navHistoryIdx_ + 1 < navHistory_.size()) {
        navHistory_.resize(navHistoryIdx_ + 1);
    }
    navHistory_.append(clamped);
    if (navHistory_.size() > 64) {
        navHistory_.removeFirst();
    }
    navHistoryIdx_ = navHistory_.size() - 1;
}

void ReaderTab::goToPageWithHistory(int pageIndex) {
    if (canvas_->pageCount() <= 0) return;
    const int clamped = std::clamp(pageIndex, 0, canvas_->pageCount() - 1);
    recordHistory(clamped);
    canvas_->goToPage(clamped);
    emit tabUpdated();
}

void ReaderTab::navigateHistory(bool back) {
    if (navHistory_.isEmpty()) return;
    const int nextIdx = back ? (navHistoryIdx_ - 1) : (navHistoryIdx_ + 1);
    if (nextIdx < 0 || nextIdx >= navHistory_.size()) return;
    navHistoryIdx_ = nextIdx;
    navigatingHistory_ = true;
    canvas_->goToPage(navHistory_[navHistoryIdx_]);
    navigatingHistory_ = false;
    emit tabUpdated();
}

void ReaderTab::openSearch() {
    if (sidebarMode_ != QStringLiteral("search")) {
        preSearchSidebarMode_ = sidebarMode_;
    }
    setSidebarMode(QStringLiteral("search"));
    searchEdit_->setFocus();
    searchEdit_->selectAll();
}

void ReaderTab::closeSearch() {
    ++searchGen_;
    searchHits_.clear();
    currentHitIndex_ = -1;
    searchCountLabel_->clear();
    searchResultList_->clear();
    if (searchOcrBanner_) searchOcrBanner_->setVisible(false);
    if (searchThumbFilterBtn_) {
        searchThumbFilterBtn_->blockSignals(true);
        searchThumbFilterBtn_->setChecked(false);
        searchThumbFilterBtn_->blockSignals(false);
    }
    thumbs_->clearPageFilter();
    thumbs_->setSearchHitOverlay({}, canvas_->viewRotation());
    canvas_->setSearchHighlights({}, -1);
    const QString restore = (preSearchSidebarMode_ == QStringLiteral("search"))
                                ? QStringLiteral("none")
                                : preSearchSidebarMode_;
    setSidebarMode(restore);
    canvas_->setFocus(Qt::OtherFocusReason);
}

void ReaderTab::runSearch() {
    ++searchGen_;
    const QString query = searchEdit_->text().trimmed();
    searchResultList_->clear();
    if (searchOcrBanner_) searchOcrBanner_->setVisible(false);
    if (query.isEmpty() || renderPdfPath_.isEmpty() || canvas_->pageCount() <= 0) {
        searchHits_.clear();
        currentHitIndex_ = -1;
        searchCountLabel_->clear();
        thumbs_->clearPageFilter();
        thumbs_->setSearchHitOverlay({}, canvas_->viewRotation());
        canvas_->setSearchHighlights({}, -1);
        applySearchThumbnailFilter();
        return;
    }
    searchCountLabel_->setText(trKo("검색 중..."));
    QVector<QSizeF> sizes;
    const int pc = canvas_->pageCount();
    sizes.reserve(pc);
    for (int i = 0; i < pc; ++i) {
        sizes.append(canvas_->pageSize(i));
    }
    QThreadPool::globalInstance()->start(
        new SearchTask(QPointer<ReaderTab>(this), searchGen_, renderPdfPath_, std::move(sizes),
                       canvas_->currentPage(), query));
}

void ReaderTab::applySearchResults(int gen, const QVector<Dx12Canvas::SearchHit>& hits, bool likelyScanned) {
    if (gen != searchGen_) return;
    searchHits_ = hits;
    searchResultList_->clear();
    if (hits.isEmpty()) {
        currentHitIndex_ = -1;
        searchCountLabel_->setText(trKo("결과 없음"));
        thumbs_->setSearchHitOverlay({}, canvas_->viewRotation());
        thumbs_->clearPageFilter();
        canvas_->setSearchHighlights({}, -1);
        if (searchOcrBanner_) {
            const bool ro = QCoreApplication::arguments().contains(QStringLiteral("--read-only"));
            searchOcrBanner_->setVisible(likelyScanned && !isHwpx_ && !ro);
        }
        applySearchThumbnailFilter();
        return;
    }
    if (searchOcrBanner_) searchOcrBanner_->setVisible(false);

    const QString query = searchEdit_->text().trimmed();
    for (int i = 0; i < hits.size(); ++i) {
        auto* item = new QListWidgetItem(
            QStringLiteral("%1쪽 · \"%2\" (#%3)").arg(hits[i].pageIndex + 1).arg(query).arg(i + 1));
        item->setData(Qt::UserRole, i);
        searchResultList_->addItem(item);
    }

    const int curPage = canvas_->currentPage();
    int best = 0;
    for (int i = 0; i < hits.size(); ++i) {
        if (hits[i].pageIndex >= curPage) {
            best = i;
            break;
        }
    }
    currentHitIndex_ = best;
    updateSearchCountLabel();
    updateSearchThumbnailOverlay();
    applySearchThumbnailFilter();
    recordHistory(hits[best].pageIndex);
    canvas_->setSearchHighlights(searchHits_, currentHitIndex_);
    emit tabUpdated();
}

void ReaderTab::updateSearchThumbnailOverlay() {
    QHash<int, QVector<QRectF>> normHits;
    for (const Dx12Canvas::SearchHit& hit : searchHits_) {
        const QSizeF sz = canvas_->pageSize(hit.pageIndex);
        if (sz.width() <= 0.1 || sz.height() <= 0.1) continue;
        const QRectF nr(
            std::clamp(hit.rect.left() / sz.width(), 0.0, 1.0),
            std::clamp(hit.rect.top() / sz.height(), 0.0, 1.0),
            std::clamp(hit.rect.width() / sz.width(), 0.0, 1.0),
            std::clamp(hit.rect.height() / sz.height(), 0.0, 1.0));
        normHits[hit.pageIndex].append(nr);
    }
    thumbs_->setSearchHitOverlay(normHits, canvas_->viewRotation());
}

void ReaderTab::applySearchThumbnailFilter() {
    if (sidebarMode_ != QStringLiteral("search")) {
        thumbs_->clearPageFilter();
        return;
    }
    const bool filterOn = searchThumbFilterBtn_ && searchThumbFilterBtn_->isChecked() && !searchHits_.isEmpty();
    if (filterOn) {
        QSet<int> matched;
        for (const Dx12Canvas::SearchHit& hit : searchHits_) {
            matched.insert(hit.pageIndex);
        }
        thumbs_->setPageFilter(matched);
        sidebarStack_->setCurrentWidget(thumbs_);
        requestVisibleThumbnails();
    } else {
        thumbs_->clearPageFilter();
        sidebarStack_->setCurrentWidget(searchResultList_);
    }
}

void ReaderTab::runSearchForSmoke(const QString& query) {
    if (sidebarMode_ != QStringLiteral("search")) {
        openSearch();
    }
    searchEdit_->setText(query);
    searchDebounce_.stop();
    runSearch();
}

void ReaderTab::setSearchThumbnailFilter(bool enabled) {
    if (searchThumbFilterBtn_) {
        searchThumbFilterBtn_->setChecked(enabled);
    }
    applySearchThumbnailFilter();
}

void ReaderTab::syncSearchHitRotation() {
    if (thumbs_ && canvas_) {
        thumbs_->setSearchHitRotation(canvas_->viewRotation());
    }
}

bool ReaderTab::isSearchOcrOfferVisible() const {
    return searchOcrBanner_ && !searchOcrBanner_->isHidden();
}

int ReaderTab::visibleThumbnailCount() const {
    return thumbs_ ? thumbs_->visibleThumbnailCount() : 0;
}

void ReaderTab::nextSearchHit() {
    if (sidebarMode_ != QStringLiteral("search")) {
        openSearch();
        return;
    }
    if (searchHits_.isEmpty()) {
        runSearch();
        return;
    }
    currentHitIndex_ = (currentHitIndex_ + 1) % searchHits_.size();
    updateSearchCountLabel();
    recordHistory(searchHits_[currentHitIndex_].pageIndex);
    canvas_->scrollToSearchHit(currentHitIndex_);
    emit tabUpdated();
}

void ReaderTab::prevSearchHit() {
    if (sidebarMode_ != QStringLiteral("search")) {
        openSearch();
        return;
    }
    if (searchHits_.isEmpty()) {
        runSearch();
        return;
    }
    currentHitIndex_ = (currentHitIndex_ - 1 + searchHits_.size()) % searchHits_.size();
    updateSearchCountLabel();
    recordHistory(searchHits_[currentHitIndex_].pageIndex);
    canvas_->scrollToSearchHit(currentHitIndex_);
    emit tabUpdated();
}

void ReaderTab::updateSearchCountLabel() {
    if (searchHits_.isEmpty() || currentHitIndex_ < 0) {
        searchCountLabel_->clear();
    } else {
        searchCountLabel_->setText(
            QStringLiteral("%1 / %2").arg(currentHitIndex_ + 1).arg(searchHits_.size()));
        searchResultList_->blockSignals(true);
        searchResultList_->setCurrentRow(currentHitIndex_);
        searchResultList_->blockSignals(false);
    }
}

void ReaderTab::syncScrollbars(int maxX, int valX, int pageX, int maxY, int valY, int pageY) {
    hScroll_->blockSignals(true);
    hScroll_->setRange(0, maxX);
    hScroll_->setPageStep(pageX);
    hScroll_->setValue(valX);
    hScroll_->setVisible(!presentationHidden_ && maxX > 0);
    hScroll_->blockSignals(false);

    vScroll_->blockSignals(true);
    vScroll_->setRange(0, maxY);
    vScroll_->setPageStep(pageY);
    vScroll_->setValue(valY);
    vScroll_->setVisible(!presentationHidden_ && maxY > 0);
    vScroll_->blockSignals(false);
}

QString ReaderTab::tabTitle(const QString& badgeMode) const {
    const QString baseName = displayPath_.isEmpty() ? trKo("새 탭") : QFileInfo(displayPath_).fileName();
    const QString name = hasUnsavedAnnotations() ? (QStringLiteral("* ") + baseName) : baseName;
    const QString docLabel = hancomLabel_.isEmpty() ? QStringLiteral("HWPX") : hancomLabel_;
    if (preparing_) {
        return QStringLiteral("%1 [%2 준비 중]").arg(name, docLabel);
    }
    if (badgeMode == QStringLiteral("none")) {
        return name;
    }
    const QString cs = isHwpx_
                           ? docLabel
                           : (canvas_->isCmyk() ? QStringLiteral("CMYK") : QStringLiteral("RGB"));
    const QString dev = canvas_->activeRenderDeviceLabel();
    if (badgeMode == QStringLiteral("color")) {
        return QStringLiteral("%1 [%2]").arg(name, cs);
    }
    if (badgeMode == QStringLiteral("device")) {
        return QStringLiteral("%1 [%2]").arg(name, dev);
    }
    if (badgeMode == QStringLiteral("mode_device")) {
        return QStringLiteral("%1 [읽기/%2]").arg(name, dev);
    }
    return QStringLiteral("%1 [%2/%3]").arg(name, cs, dev);
}

void ReaderTab::setSidebarVisible(bool visible) {
    setSidebarMode(visible ? (sidebarMode_ == QStringLiteral("none") ? QStringLiteral("thumbnails") : sidebarMode_)
                           : QStringLiteral("none"));
}

bool ReaderTab::isSidebarVisible() const {
    return sidebarContainer_->isVisible();
}

void ReaderTab::setSidebarMode(const QString& mode) {
    QString normalized = mode.toLower();
    if (normalized != QStringLiteral("none") &&
        normalized != QStringLiteral("thumbnails") &&
        normalized != QStringLiteral("pages") &&
        normalized != QStringLiteral("bookmarks") &&
        normalized != QStringLiteral("search")) {
        normalized = QStringLiteral("thumbnails");
    }
    sidebarMode_ = normalized;
    if (presentationHidden_) {
        sidebarContainer_->setVisible(false);
        return;
    }
    if (normalized != QStringLiteral("search")) {
        thumbs_->clearPageFilter();
    }
    if (normalized == QStringLiteral("none")) {
        sidebarContainer_->setVisible(false);
        searchBar_->setVisible(false);
    } else if (normalized == QStringLiteral("pages")) {
        sidebarContainer_->setVisible(true);
        searchBar_->setVisible(false);
        sidebarTitleBtn_->setText(trKo("페이지 번호 목록"));
        sidebarStack_->setCurrentWidget(pageList_);
    } else if (normalized == QStringLiteral("bookmarks")) {
        sidebarContainer_->setVisible(true);
        searchBar_->setVisible(false);
        sidebarTitleBtn_->setText(trKo("책갈피"));
        sidebarStack_->setCurrentWidget(outlineTree_);
    } else if (normalized == QStringLiteral("search")) {
        sidebarContainer_->setVisible(true);
        searchBar_->setVisible(true);
        sidebarTitleBtn_->setText(trKo("문서에서 찾기"));
        applySearchThumbnailFilter();
    } else {
        sidebarContainer_->setVisible(true);
        searchBar_->setVisible(false);
        sidebarTitleBtn_->setText(trKo("페이지 미리보기"));
        sidebarStack_->setCurrentWidget(thumbs_);
        requestVisibleThumbnails();
    }
    emit sidebarModeChanged(sidebarMode_);
    emit tabUpdated();
}

void ReaderTab::setPresentationChromeHidden(bool hidden) {
    presentationHidden_ = hidden;
    canvas_->setPresentationMode(hidden);
    if (hidden) {
        sidebarContainer_->setVisible(false);
        vScroll_->setVisible(false);
        hScroll_->setVisible(false);
    } else {
        setSidebarMode(sidebarMode_);
        vScroll_->setVisible(vScroll_->maximum() > 0);
        hScroll_->setVisible(hScroll_->maximum() > 0);
    }
}

void ReaderTab::applyTheme(bool dark, bool docNight) {
    canvas_->setDarkTheme(dark);
    canvas_->setDocumentNight(docNight);
}

MainWindow::MainWindow(bool smokeMode, QWidget* parent)
    : QMainWindow(parent, Qt::Window | Qt::FramelessWindowHint |
                          Qt::WindowSystemMenuHint | Qt::WindowMinMaxButtonsHint)
    , smokeMode_(smokeMode)
    , sceneService_(new SceneService(this)) {
    embeddedMode_ = QCoreApplication::arguments().contains(QStringLiteral("--embedded"));
    readOnlyMode_ = QCoreApplication::arguments().contains(QStringLiteral("--read-only"));
    const QString themePref = settings_.themeMode();
    darkTheme_ = (themePref == QStringLiteral("dark")) ||
                 (themePref == QStringLiteral("system") && SettingsStore::isSystemDarkTheme());
    cpuDefault_ = (settings_.renderBackend() == QStringLiteral("cpu"));

    setWindowTitle(formatMainWindowTitle());
    if (!qApp->windowIcon().isNull()) {
        setWindowIcon(qApp->windowIcon());
    }
    resize(1240, 840);
    setMinimumSize(720, 480);
    setAcceptDrops(true);
    applySceneDiskCacheSetting();
    setupUi();
    applyFluentTheme(qApp, darkTheme_);
    if (chrome_) chrome_->applyTheme(darkTheme_);
    homePage_->applyTheme(darkTheme_);
    syncAppearanceActions();
    syncToolbar();
    refreshPowerMode(true);

    if (!smokeMode_) {
        powerPollTimer_.setInterval(3000);
        connect(&powerPollTimer_, &QTimer::timeout, this, [this]() {
            if (isVisible() && !isMinimized()) {
                refreshPowerMode(false);
            }
        });
        powerPollTimer_.start();
    }

    sessionSaveTimer_.setSingleShot(true);
    sessionSaveTimer_.setInterval(1500);
    connect(&sessionSaveTimer_, &QTimer::timeout, this, &MainWindow::persistSessionAndPositions);
}

MainWindow::~MainWindow() {
    if (powerNotifyAcDc_) {
        UnregisterPowerSettingNotification(static_cast<HPOWERNOTIFY>(powerNotifyAcDc_));
        powerNotifyAcDc_ = nullptr;
    }
    if (powerNotifySaver_) {
        UnregisterPowerSettingNotification(static_cast<HPOWERNOTIFY>(powerNotifySaver_));
        powerNotifySaver_ = nullptr;
    }
}

void MainWindow::showEvent(QShowEvent* event) {
    QMainWindow::showEvent(event);
    applyWin32WindowIcons(this);
    applyWindows11RoundedCorners(this);
    applyWindowDarkTitleBar(this, darkTheme_);
    if (!smokeMode_ && !powerNotifyAcDc_) {
        static const GUID kGuidAcDc = {
            0x5d3e9a59u, 0xe9d5u, 0x4b00u,
            {0xa6, 0xbd, 0xff, 0x34, 0xff, 0x51, 0x65, 0x48}
        };
        static const GUID kGuidPowerSaving = {
            0xe00958c0u, 0xc213u, 0x4aceu,
            {0xac, 0x77, 0xfe, 0xcc, 0xed, 0x2e, 0xee, 0xa5}
        };
        const HWND hwnd = reinterpret_cast<HWND>(winId());
        powerNotifyAcDc_ = RegisterPowerSettingNotification(hwnd, &kGuidAcDc, DEVICE_NOTIFY_WINDOW_HANDLE);
        powerNotifySaver_ = RegisterPowerSettingNotification(hwnd, &kGuidPowerSaving, DEVICE_NOTIFY_WINDOW_HANDLE);
    }
}

void MainWindow::closeEvent(QCloseEvent* event) {
    if (!smokeMode_ && !embeddedMode_ && tabs_) {
        for (int i = 0; i < tabs_->count(); ++i) {
            auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(i));
            if (tab && tab->hasUnsavedAnnotations()) {
                tabs_->setCurrentIndex(i);
                const auto btn = QMessageBox::question(
                    this, QStringLiteral("저장하지 않은 주석"),
                    QStringLiteral("'%1'에 저장하지 않은 주석 변경 사항이 있습니다.\n저장할까요?")
                        .arg(QFileInfo(tab->displayPath()).fileName()),
                    QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
                if (btn == QMessageBox::Cancel) {
                    event->ignore();
                    return;
                }
                if (btn == QMessageBox::Save && !tab->saveReaderAnnotations()) {
                    event->ignore();
                    return;
                }
            }
        }
    }
    for (int i = editorWindows_.size() - 1; i >= 0; --i) {
        if (EditorWindow* ew = editorWindows_.at(i).data()) {
            if (!ew->close()) {
                event->ignore();
                return;
            }
        }
    }
    editorWindows_.clear();
    sessionSaveTimer_.stop();
    if (!smokeMode_ && !embeddedMode_) {
        SessionState state = captureSessionState();
        for (const SessionTabState& ts : state.tabs) {
            if (!ts.path.isEmpty() && ts.view.valid) {
                settings_.saveReadingPosition(ts.path, ts.view);
            }
        }
        if (!updateHandoffInProgress_ && backgroundUpdater_ && backgroundUpdater_->hasReadyUpdate()) {
            int otherWindows = 0;
            for (QWidget* top : QApplication::topLevelWidgets()) {
                if (qobject_cast<MainWindow*>(top) && top != this && top->isVisible()) {
                    ++otherWindows;
                }
            }
            if (otherWindows == 0) {
                settings_.writeUpdateSession(state);
                if (!backgroundUpdater_->installOnClose(isMsixPackagedShell())) {
                    settings_.takeUpdateSession();
                }
            }
        }
        if (backgroundUpdater_) {
            backgroundUpdater_->cancel();
        }
        state.tabs.clear();
        state.activeIndex = -1;
        settings_.saveSession(state);
    }
    QMainWindow::closeEvent(event);
}

void MainWindow::changeEvent(QEvent* event) {
    QMainWindow::changeEvent(event);
    if (!event) return;
    if (event->type() == QEvent::WindowStateChange) {
        if (homePage_) {
            homePage_->setWindowMinimized(isMinimized());
        }
        if (!smokeMode_) {
            if (isMinimized()) {
                powerPollTimer_.stop();
            } else if (!powerPollTimer_.isActive()) {
                powerPollTimer_.start();
                refreshPowerMode(false);
            }
        }
    }
    if (event->type() == QEvent::WindowActivate ||
        (event->type() == QEvent::ActivationChange && isActiveWindow())) {
        refreshPowerMode(false);
    }
}

void MainWindow::refreshPowerMode(bool force) {
    const auto ps = spdf_power::query_power_status();
    const bool coreChanged = (ps.battery_saver != powerSaver_) || (ps.on_battery != onBattery_);
    const bool reasonChanged = (ps.energy_saver != powerEnergySaver_) || (ps.efficiency_overlay != powerEfficiencyOverlay_);
    if (!force && !coreChanged && !reasonChanged) {
        return;
    }
    powerSaver_ = ps.battery_saver;
    onBattery_ = ps.on_battery;
    powerEnergySaver_ = ps.energy_saver;
    powerEfficiencyOverlay_ = ps.efficiency_overlay;
    if (force || coreChanged) {
        RasterWorkerPool::instance().setPowerSaver(powerSaver_);
        if (sceneService_) {
            sceneService_->setPowerSaver(powerSaver_);
        }
        if (homePage_) {
            homePage_->setPowerSaver(powerSaver_);
        }
        if (tabs_) {
            for (int i = 0; i < tabs_->count(); ++i) {
                if (auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(i))) {
                    tab->canvas()->setPowerSaver(powerSaver_);
                }
            }
        }
    }
    syncToolbar();
}

bool MainWindow::nativeEvent(const QByteArray& eventType, void* message, qintptr* result) {
    if (eventType == "windows_generic_MSG" || eventType == "windows_dispatcher_MSG") {
        auto* msg = static_cast<MSG*>(message);
        if (msg && msg->message == 0x0218 /* WM_POWERBROADCAST */ &&
            (msg->wParam == 0x000A /* PBT_APMPOWERSTATUSCHANGE */ ||
             msg->wParam == 0x8013 /* PBT_POWERSETTINGCHANGE */)) {
            refreshPowerMode();
        }
        if (msg && msg->message == 0x02E0 /* WM_DPICHANGED */ && msg->lParam != 0) {
            const auto* suggested = reinterpret_cast<const RECT*>(msg->lParam);
            SetWindowPos(reinterpret_cast<HWND>(winId()), nullptr,
                         suggested->left, suggested->top,
                         suggested->right - suggested->left,
                         suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            if (auto* tab = currentTab()) {
                tab->canvas()->update();
            }
            if (result) *result = 0;
            return true;
        }
    }
    if (handleNativeFramelessEvent(this, eventType, message, result)) {
        return true;
    }
    return QMainWindow::nativeEvent(eventType, message, result);
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event) {
    if (watched == captionTabBar_ && captionTabBar_) {
        if (event->type() == QEvent::MouseButtonPress) {
            auto* me = static_cast<QMouseEvent*>(event);
            if (me->button() == Qt::LeftButton) {
                tabDragIndex_ = captionTabBar_->tabAt(me->pos());
                tabDragStartPos_ = me->pos();
                tabDragActive_ = (tabDragIndex_ >= 0);
            }
        } else if (event->type() == QEvent::MouseButtonRelease && tabDragActive_) {
            auto* me = static_cast<QMouseEvent*>(event);
            const int idx = tabDragIndex_;
            const int dy = std::abs(me->pos().y() - tabDragStartPos_.y());
            tabDragActive_ = false;
            tabDragIndex_ = -1;
            if (idx >= 0 && idx < tabs_->count() && dy > 44 && !captionTabBar_->rect().adjusted(-12, -28, 12, 28).contains(me->pos())) {
                detachTabToNewWindow(idx);
                return true;
            }
        } else if (event->type() == QEvent::MouseButtonRelease) {
            auto* me = static_cast<QMouseEvent*>(event);
            if (me->button() == Qt::MiddleButton) {
                const int idx = captionTabBar_->tabAt(me->pos());
                if (idx >= 0 && idx < tabs_->count()) {
                    onCloseTab(idx);
                    return true;
                }
            }
        }
    }
    if (watched == pageJumpEdit_ && pageJumpEdit_) {
        if (event->type() == QEvent::FocusIn || event->type() == QEvent::MouseButtonPress) {
            QTimer::singleShot(0, pageJumpEdit_, &QLineEdit::selectAll);
        } else if (event->type() == QEvent::KeyPress) {
            auto* keyEv = static_cast<QKeyEvent*>(event);
            if (keyEv->key() == Qt::Key_Escape) {
                if (auto* tab = currentTab()) {
                    if (tab->canvas()->hasDocument()) {
                        pageJumpEdit_->setText(QString::number(tab->canvas()->currentPage() + 1));
                    }
                    tab->canvas()->setFocus(Qt::OtherFocusReason);
                } else {
                    pageJumpEdit_->clearFocus();
                }
                return true;
            }
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::setupUi() {
    captionTabBar_ = new QTabBar(this);
    captionTabBar_->setContextMenuPolicy(Qt::CustomContextMenu);
    captionTabBar_->installEventFilter(this);
    connect(captionTabBar_, &QWidget::customContextMenuRequested,
            this, &MainWindow::onTabBarContextMenu);

    chrome_ = new WindowChrome(this, captionTabBar_, this);
    setMenuWidget(chrome_);
    connect(chrome_, &WindowChrome::homeRequested, this, &MainWindow::showHome);

    commandBar_ = addToolBar(trKo("명령 모음"));
    commandBar_->setObjectName(QStringLiteral("command_bar"));
    commandBar_->setMovable(false);
    commandBar_->setFloatable(false);
    commandBar_->setIconSize(QSize(20, 20));
    commandBar_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    commandBar_->setContextMenuPolicy(Qt::PreventContextMenu);
    commandBar_->toggleViewAction()->setVisible(false);

    // File actions
    reopenTabAct_ = new QAction(QStringLiteral("닫은 탭 다시 열기"), this);
    reopenTabAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_T));
    reopenTabAct_->setShortcutContext(Qt::WindowShortcut);
    reopenTabAct_->setEnabled(false);
    connect(reopenTabAct_, &QAction::triggered, this, [this]() {
        while (!closedTabs_.isEmpty()) {
            const SessionTabState closed = closedTabs_.takeLast();
            reopenTabAct_->setEnabled(!closedTabs_.isEmpty());
            if (QFileInfo::exists(closed.path)) {
                openDocument(closed.path, closed.view.valid ? &closed.view : nullptr);
                if (auto* tab = currentTab(); tab && !closed.sidebarMode.isEmpty()) {
                    tab->setSidebarMode(closed.sidebarMode);
                }
                return;
            }
        }
    });

    openAct_ = new QAction(fluentIcon(QStringLiteral("open")), trKo("열기..."), this);
    openAct_->setShortcut(QKeySequence::Open);
    openAct_->setShortcutContext(Qt::WindowShortcut);
    openAct_->setToolTip(QStringLiteral("열기... (Ctrl+O)"));
    connect(openAct_, &QAction::triggered, this, &MainWindow::onOpenDialog);

    newTabAct_ = new QAction(fluentIcon(QStringLiteral("open")), trKo("새 탭"), this);
    newTabAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_T));
    newTabAct_->setShortcutContext(Qt::WindowShortcut);
    connect(newTabAct_, &QAction::triggered, this, &MainWindow::onOpenDialog);

    newWindowAct_ = new QAction(fluentIcon(QStringLiteral("external")), trKo("새 창"), this);
    newWindowAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_N));
    newWindowAct_->setShortcutContext(Qt::WindowShortcut);
    connect(newWindowAct_, &QAction::triggered, this, [this]() {
        QStringList args{QStringLiteral("--new-window")};
        if (embeddedMode_) args.append(QStringLiteral("--embedded"));
        if (QCoreApplication::arguments().contains(QStringLiteral("--read-only"))) {
            args.append(QStringLiteral("--read-only"));
        }
        QProcess::startDetached(QCoreApplication::applicationFilePath(), args);
    });

    printAct_ = new QAction(fluentIcon(QStringLiteral("print")), trKo("인쇄..."), this);
    printAct_->setShortcut(QKeySequence::Print);
    printAct_->setShortcutContext(Qt::WindowShortcut);
    printAct_->setToolTip(QStringLiteral("인쇄... (Ctrl+P)"));
    connect(printAct_, &QAction::triggered, this, &MainWindow::printCurrentDocument);

    openEditorAct_ = new QAction(fluentIcon(QStringLiteral("magic_wand")), QStringLiteral("편집 창에서 열기"), this);
    openEditorAct_->setVisible(!QCoreApplication::arguments().contains("--read-only"));
    openEditorAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_E));
    openEditorAct_->setShortcutContext(Qt::WindowShortcut);
    openEditorAct_->setToolTip(QStringLiteral("PDF 편집 작업 공간에서 문서를 편집합니다 (Ctrl+E)"));
    connect(openEditorAct_, &QAction::triggered, this, [this]() {
        const QString docPath = (stack_->currentWidget() == tabs_ && currentTab())
                                    ? currentTab()->displayPath()
                                    : QString();
        openEditor(docPath);
    });

    homeAct_ = new QAction(fluentIcon(QStringLiteral("home")), QStringLiteral("홈 화면"), this);
    connect(homeAct_, &QAction::triggered, this, &MainWindow::showHome);

    openLocationAct_ = new QAction(
        fluentIcon(QStringLiteral("external")), trKo("탐색기에서 현재 위치 열기"), this);
    connect(openLocationAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            if (!tab->displayPath().isEmpty()) {
                revealInExplorer(tab->displayPath());
            }
        }
    });

    preferencesAct_ = new QAction(fluentIcon(QStringLiteral("settings")), QStringLiteral("환경설정..."), this);
    preferencesAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Comma));
    preferencesAct_->setShortcutContext(Qt::WindowShortcut);
    preferencesAct_->setToolTip(QStringLiteral("환경설정 (Ctrl+,)"));
    connect(preferencesAct_, &QAction::triggered, this, &MainWindow::showPreferencesDialog);

    closeTabAct_ = new QAction(fluentIcon(QStringLiteral("close")), trKo("탭 닫기"), this);
    closeTabAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_W));
    closeTabAct_->setShortcutContext(Qt::WindowShortcut);
    connect(closeTabAct_, &QAction::triggered, this, [this]() {
        if (stack_->currentWidget() == tabs_ && tabs_->currentIndex() >= 0) {
            onCloseTab(tabs_->currentIndex());
        }
    });

    auto* nextTabSc = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Tab), this);
    nextTabSc->setContext(Qt::WindowShortcut);
    connect(nextTabSc, &QShortcut::activated, this, [this]() {
        if (tabs_ && tabs_->count() > 1) {
            showTabs();
            tabs_->setCurrentIndex((tabs_->currentIndex() + 1) % tabs_->count());
        }
    });
    auto prevTabSlot = [this]() {
        if (tabs_ && tabs_->count() > 1) {
            showTabs();
            tabs_->setCurrentIndex((tabs_->currentIndex() - 1 + tabs_->count()) % tabs_->count());
        }
    };
    auto* prevTabSc = new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Tab), this);
    prevTabSc->setContext(Qt::WindowShortcut);
    connect(prevTabSc, &QShortcut::activated, this, prevTabSlot);
    auto* prevBacktabSc = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Backtab), this);
    prevBacktabSc->setContext(Qt::WindowShortcut);
    connect(prevBacktabSc, &QShortcut::activated, this, prevTabSlot);

    quitAct_ = new QAction(fluentIcon(QStringLiteral("power")), trKo("종료"), this);
    quitAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Q));
    quitAct_->setShortcutContext(Qt::WindowShortcut);
    connect(quitAct_, &QAction::triggered, this, &QWidget::close);

    // Edit actions
    copyAct_ = new QAction(fluentIcon(QStringLiteral("copy")), trKo("복사"), this);
    copyAct_->setShortcut(QKeySequence::Copy);
    copyAct_->setShortcutContext(Qt::WindowShortcut);
    connect(copyAct_, &QAction::triggered, this, [this]() {
        if (auto* le = qobject_cast<QLineEdit*>(QApplication::focusWidget())) {
            le->copy();
            return;
        }
        if (auto* tab = currentTab()) {
            tab->canvas()->copySelection();
        }
    });

    copyReadingOrderAct_ = new QAction(fluentIcon(QStringLiteral("copy")), QStringLiteral("읽기 순서로 복사"), this);
    copyReadingOrderAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_C));
    copyReadingOrderAct_->setShortcutContext(Qt::WindowShortcut);
    connect(copyReadingOrderAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->canvas()->copyReadingOrderSelection();
        }
    });

    annotUndoAct_ = new QAction(fluentIcon(QStringLiteral("undo")), trKo("실행 취소"), this);
    annotUndoAct_->setShortcut(QKeySequence::Undo);
    annotUndoAct_->setShortcutContext(Qt::WindowShortcut);
    connect(annotUndoAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) tab->undoReaderAnnotation();
    });

    annotRedoAct_ = new QAction(fluentIcon(QStringLiteral("redo")), trKo("다시 실행"), this);
    annotRedoAct_->setShortcut(QKeySequence::Redo);
    annotRedoAct_->setShortcutContext(Qt::WindowShortcut);
    connect(annotRedoAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) tab->redoReaderAnnotation();
    });

    annotSaveAct_ = new QAction(fluentIcon(QStringLiteral("save")), trKo("저장"), this);
    annotSaveAct_->setShortcut(QKeySequence::Save);
    annotSaveAct_->setShortcutContext(Qt::WindowShortcut);
    connect(annotSaveAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) tab->saveReaderAnnotations();
    });

    annotSaveAsAct_ = new QAction(fluentIcon(QStringLiteral("save")), trKo("다른 이름으로 저장..."), this);
    connect(annotSaveAsAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) tab->saveReaderAnnotationsAs();
    });

    highlightAct_ = new QAction(fluentIcon(QStringLiteral("notes")), QStringLiteral("선택 영역 하이라이트"), this);
    highlightAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_H));
    highlightAct_->setShortcutContext(Qt::WindowShortcut);
    connect(highlightAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->highlightSelection();
        }
    });

    noteAct_ = new QAction(fluentIcon(QStringLiteral("notes")), trKo("메모 추가"), this);
    noteAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_M));
    noteAct_->setShortcutContext(Qt::WindowShortcut);
    connect(noteAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->startNotePlacement();
        }
    });

    signStampAct_ = new QAction(fluentIcon(QStringLiteral("signature")), QStringLiteral("서명/도장 삽입..."), this);
    signStampAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_S));
    signStampAct_->setShortcutContext(Qt::WindowShortcut);
    connect(signStampAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->startSignaturePlacement();
        }
    });

    formHighlightAct_ = new QAction(fluentIcon(QStringLiteral("form_field")), QStringLiteral("양식 필드 강조"), this);
    formHighlightAct_->setCheckable(true);
    formHighlightAct_->setChecked(true);
    connect(formHighlightAct_, &QAction::toggled, this, [this](bool on) {
        if (auto* tab = currentTab()) {
            tab->setFormHighlightEnabled(on);
        }
    });

    annotManagerAct_ = new QAction(fluentIcon(QStringLiteral("notes")), trKo("주석 관리..."), this);
    annotManagerAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_M));
    annotManagerAct_->setShortcutContext(Qt::WindowShortcut);
    connect(annotManagerAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->openAnnotationManager();
        }
    });

    addBookmarkAct_ = new QAction(fluentIcon(QStringLiteral("notes")), QStringLiteral("책갈피 추가..."), this);
    addBookmarkAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_B));
    addBookmarkAct_->setShortcutContext(Qt::WindowShortcut);
    connect(addBookmarkAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->addBookmarkAtCurrentPage();
        }
    });

    selectAllAct_ = new QAction(fluentIcon(QStringLiteral("select_all")), trKo("현재 페이지 모두 선택"), this);
    selectAllAct_->setShortcut(QKeySequence::SelectAll);
    selectAllAct_->setShortcutContext(Qt::WindowShortcut);
    connect(selectAllAct_, &QAction::triggered, this, [this]() {
        if (auto* le = qobject_cast<QLineEdit*>(QApplication::focusWidget())) {
            le->selectAll();
            return;
        }
        if (auto* tab = currentTab()) {
            tab->canvas()->selectAllOnCurrentPage();
        }
    });

    searchAct_ = new QAction(fluentIcon(QStringLiteral("search")), trKo("찾기..."), this);
    searchAct_->setShortcut(QKeySequence::Find);
    searchAct_->setShortcutContext(Qt::WindowShortcut);
    searchAct_->setToolTip(QStringLiteral("찾기... (Ctrl+F)"));
    connect(searchAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->openSearch();
        }
    });

    findNextAct_ = new QAction(fluentIcon(QStringLiteral("chevron_down")), trKo("다음 찾기"), this);
    findNextAct_->setShortcut(QKeySequence(Qt::Key_F3));
    findNextAct_->setShortcutContext(Qt::WindowShortcut);
    connect(findNextAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->nextSearchHit();
        }
    });

    findPrevAct_ = new QAction(fluentIcon(QStringLiteral("chevron_up")), trKo("이전 찾기"), this);
    findPrevAct_->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_F3));
    findPrevAct_->setShortcutContext(Qt::WindowShortcut);
    connect(findPrevAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->prevSearchHit();
        }
    });

    // View actions
    rotateCcwAct_ = new QAction(fluentIcon(QStringLiteral("rotate_ccw")), trKo("왼쪽으로 회전"), this);
    rotateCcwAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_BracketLeft));
    rotateCcwAct_->setShortcutContext(Qt::WindowShortcut);
    rotateCcwAct_->setToolTip(QStringLiteral("현재 페이지 보기만 반시계 방향으로 회전합니다 (PDF 파일은 수정하지 않음)"));
    connect(rotateCcwAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->canvas()->rotateViewCcw();
            tab->syncSearchHitRotation();
        }
    });

    rotateCwAct_ = new QAction(fluentIcon(QStringLiteral("rotate_cw")), trKo("오른쪽으로 회전"), this);
    rotateCwAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_BracketRight));
    rotateCwAct_->setShortcutContext(Qt::WindowShortcut);
    rotateCwAct_->setToolTip(QStringLiteral("현재 페이지 보기만 시계 방향으로 회전합니다 (PDF 파일은 수정하지 않음)"));
    connect(rotateCwAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->canvas()->rotateViewCw();
            tab->syncSearchHitRotation();
        }
    });

    backViewAct_ = new QAction(fluentIcon(QStringLiteral("back")), trKo("이전 보기"), this);
    backViewAct_->setShortcut(QKeySequence(Qt::ALT | Qt::Key_Left));
    backViewAct_->setShortcutContext(Qt::WindowShortcut);
    connect(backViewAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->navigateHistory(true);
        }
    });

    forwardViewAct_ = new QAction(fluentIcon(QStringLiteral("external")), trKo("다음 보기"), this);
    forwardViewAct_->setShortcut(QKeySequence(Qt::ALT | Qt::Key_Right));
    forwardViewAct_->setShortcutContext(Qt::WindowShortcut);
    connect(forwardViewAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->navigateHistory(false);
        }
    });

    zoomInAct_ = new QAction(fluentIcon(QStringLiteral("zoom_in")), trKo("확대"), this);
    zoomInAct_->setShortcuts({
        QKeySequence::ZoomIn,
        QKeySequence(Qt::CTRL | Qt::Key_Equal),
        QKeySequence(Qt::CTRL | Qt::Key_Plus),
    });
    zoomInAct_->setShortcutContext(Qt::WindowShortcut);
    zoomInAct_->setToolTip(QStringLiteral("확대 (Ctrl+=)"));
    connect(zoomInAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->canvas()->setZoom(tab->canvas()->zoom() * 1.25);
        }
    });

    zoomOutAct_ = new QAction(fluentIcon(QStringLiteral("zoom_out")), trKo("축소"), this);
    zoomOutAct_->setShortcuts({QKeySequence::ZoomOut, QKeySequence(Qt::CTRL | Qt::Key_Minus)});
    zoomOutAct_->setShortcutContext(Qt::WindowShortcut);
    zoomOutAct_->setToolTip(QStringLiteral("축소 (Ctrl+-)"));
    connect(zoomOutAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->canvas()->setZoom(tab->canvas()->zoom() / 1.25);
        }
    });

    zoomInFineAct_ = new QAction(fluentIcon(QStringLiteral("zoom_in")), trKo("1% 확대"), this);
    zoomInFineAct_->setShortcuts({
        QKeySequence(Qt::ALT | Qt::Key_Equal),
        QKeySequence(Qt::ALT | Qt::Key_Plus),
    });
    zoomInFineAct_->setShortcutContext(Qt::WindowShortcut);
    connect(zoomInFineAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->canvas()->setZoom(tab->canvas()->zoom() + 0.01);
        }
    });

    zoomOutFineAct_ = new QAction(fluentIcon(QStringLiteral("zoom_out")), trKo("1% 축소"), this);
    zoomOutFineAct_->setShortcut(QKeySequence(Qt::ALT | Qt::Key_Minus));
    zoomOutFineAct_->setShortcutContext(Qt::WindowShortcut);
    connect(zoomOutFineAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->canvas()->setZoom(tab->canvas()->zoom() - 0.01);
        }
    });

    fitWidthAct_ = new QAction(fluentIcon(QStringLiteral("fit_width")), trKo("폭 맞춤"), this);
    fitWidthAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_0));
    fitWidthAct_->setShortcutContext(Qt::WindowShortcut);
    fitWidthAct_->setToolTip(QStringLiteral("폭 맞춤 (Ctrl+0)"));
    connect(fitWidthAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->canvas()->fitWidth();
        }
    });

    fitPageAct_ = new QAction(fluentIcon(QStringLiteral("fit_page")), trKo("쪽 맞춤"), this);
    fitPageAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_9));
    fitPageAct_->setShortcutContext(Qt::WindowShortcut);
    fitPageAct_->setToolTip(QStringLiteral("쪽 맞춤 (Ctrl+9)"));
    connect(fitPageAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->canvas()->fitPage();
        }
    });

    actualSizeAct_ = new QAction(fluentIcon(QStringLiteral("actual_size")), QStringLiteral("실제 크기 (100%)"), this);
    actualSizeAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_1));
    actualSizeAct_->setShortcutContext(Qt::WindowShortcut);
    actualSizeAct_->setToolTip(QStringLiteral("실제 크기 100% (Ctrl+1)"));
    connect(actualSizeAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->canvas()->actualSize();
        }
    });

    twoPageAct_ = new QAction(fluentIcon(QStringLiteral("two_page")), trKo("두 장 보기"), this);
    twoPageAct_->setCheckable(true);
    twoPageAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_2));
    twoPageAct_->setShortcutContext(Qt::WindowShortcut);
    twoPageAct_->setToolTip(QStringLiteral("두 장 보기 (Ctrl+Shift+2)"));
    connect(twoPageAct_, &QAction::toggled, this, [this](bool on) {
        if (auto* tab = currentTab()) {
            tab->canvas()->setTwoPageMode(on);
        }
    });

    scrollModeRibbonAct_ = new QAction(
        fluentIcon(QStringLiteral("scroll_continuous")), QStringLiteral("페이지 넘김 방식"), this);
    scrollModeRibbonAct_->setCheckable(true);
    connect(scrollModeRibbonAct_, &QAction::triggered, this, [this]() {
        const bool isSingle = (settings_.pageScrollMode() == QStringLiteral("single"));
        selectPageScrollMode(isSingle ? QStringLiteral("continuous") : QStringLiteral("single"));
    });

    sidebarCycleAct_ = new QAction(fluentIcon(QStringLiteral("sidebar_left")), trKo("왼쪽 패널 전환"), this);
    sidebarCycleAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_B));
    sidebarCycleAct_->setShortcutContext(Qt::WindowShortcut);
    connect(sidebarCycleAct_, &QAction::triggered, this, &MainWindow::cycleSidebarMode);

    presentationAct_ = new QAction(fluentIcon(QStringLiteral("presentation")), trKo("프레젠테이션 모드"), this);
    presentationAct_->setCheckable(true);
    presentationAct_->setShortcut(QKeySequence(Qt::Key_F5));
    presentationAct_->setShortcutContext(Qt::WindowShortcut);
    presentationAct_->setToolTip(QStringLiteral("프레젠테이션 모드 (F5)"));
    connect(presentationAct_, &QAction::triggered, this, &MainWindow::togglePresentationMode);

    fullAct_ = new QAction(fluentIcon(QStringLiteral("fullscreen")), trKo("전체화면"), this);
    fullAct_->setCheckable(true);
    fullAct_->setShortcut(QKeySequence(Qt::Key_F11));
    fullAct_->setShortcutContext(Qt::WindowShortcut);
    fullAct_->setToolTip(QStringLiteral("전체화면 (F11)"));
    connect(fullAct_, &QAction::triggered, this, &MainWindow::toggleFullScreenMode);

    nextAct_ = new QAction(fluentIcon(QStringLiteral("chevron_down")), trKo("다음 페이지"), this);
    nextAct_->setShortcut(QKeySequence(Qt::Key_PageDown));
    nextAct_->setShortcutContext(Qt::WindowShortcut);
    connect(nextAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            const int step = tab->canvas()->isTwoPageMode() ? 2 : 1;
            tab->goToPageWithHistory(tab->canvas()->currentPage() + step);
        }
    });

    gotoPageAct_ = new QAction(fluentIcon(QStringLiteral("pages")), QStringLiteral("페이지로 이동..."), this);
    gotoPageAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_G));
    gotoPageAct_->setShortcutContext(Qt::WindowShortcut);
    gotoPageAct_->setToolTip(QStringLiteral("페이지 번호를 입력해 바로 이동합니다 (Ctrl+G)"));
    connect(gotoPageAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            if (tab->canvas()->hasDocument() && pageJumpEdit_) {
                pageJumpEdit_->show();
                pageJumpEdit_->setFocus(Qt::ShortcutFocusReason);
                pageJumpEdit_->selectAll();
            }
        }
    });

    prevAct_ = new QAction(fluentIcon(QStringLiteral("chevron_up")), trKo("이전 페이지"), this);
    prevAct_->setShortcut(QKeySequence(Qt::Key_PageUp));
    prevAct_->setShortcutContext(Qt::WindowShortcut);
    connect(prevAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            const int step = tab->canvas()->isTwoPageMode() ? 2 : 1;
            tab->goToPageWithHistory(tab->canvas()->currentPage() - step);
        }
    });

    toolGroup_ = new QActionGroup(this);
    toolGroup_->setExclusive(true);

    selectToolAct_ = new QAction(fluentIcon(QStringLiteral("text_select")), trKo("텍스트 선택 도구"), this);
    selectToolAct_->setCheckable(true);
    selectToolAct_->setChecked(true);
    selectToolAct_->setToolTip(trKo("텍스트 선택 도구"));
    toolGroup_->addAction(selectToolAct_);
    connect(selectToolAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->canvas()->setToolMode(Dx12Canvas::ToolMode::TextSelect);
        }
    });

    handAct_ = new QAction(fluentIcon(QStringLiteral("hand")), trKo("손 도구"), this);
    handAct_->setCheckable(true);
    handAct_->setToolTip(trKo("손 도구"));
    toolGroup_->addAction(handAct_);
    connect(handAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->canvas()->setToolMode(Dx12Canvas::ToolMode::HandPan);
        }
    });

    favAct_ = new QAction(fluentIcon(QStringLiteral("star")), trKo("즐겨찾기 추가"), this);
    favAct_->setToolTip(trKo("즐겨찾기 추가"));
    connect(favAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            if (!tab->displayPath().isEmpty()) {
                settings_.toggleFavorite(tab->displayPath());
                homePage_->refresh();
                syncToolbar();
            }
        }
    });

    helpAct_ = new QAction(trKo("사용법"), this);
    helpAct_->setShortcut(QKeySequence(Qt::Key_F1));
    helpAct_->setShortcutContext(Qt::WindowShortcut);
    connect(helpAct_, &QAction::triggered, this, &MainWindow::showHelpDialog);

    licenseAct_ = new QAction(fluentIcon(QStringLiteral("license")), QStringLiteral("오픈소스 라이선스..."), this);
    connect(licenseAct_, &QAction::triggered, this, &MainWindow::showLicensesDialog);

    checkUpdateAct_ = new QAction(fluentIcon(QStringLiteral("update")), trKo("업데이트 확인..."), this);
    checkUpdateAct_->setVisible(!embeddedMode_ && !isMsixPackagedShell());
    connect(checkUpdateAct_, &QAction::triggered, this, [this]() { checkForUpdates(false); });

    aboutAct_ = new QAction(fluentIcon(QStringLiteral("info")), QStringLiteral("Leaflet 정보..."), this);
    connect(aboutAct_, &QAction::triggered, this, [this]() {
        QMessageBox::about(
            this,
            QStringLiteral("Leaflet 정보"),
            QStringLiteral("Leaflet v%1\nPDF 리더 · 편집기").arg(QStringLiteral(LEAFLET_APP_VERSION))
        );
    });

    buildMenus();

    // Reader command bar layout
    commandBar_->addAction(openAct_);
    commandBar_->addAction(printAct_);

    themeRibbonBtn_ = new QToolButton(commandBar_);
    themeRibbonBtn_->setObjectName(QStringLiteral("themeRibbonButton"));
    themeRibbonBtn_->setText(QStringLiteral("다크 모드"));
    themeRibbonBtn_->setAccessibleName(QStringLiteral("다크 모드"));
    themeRibbonBtn_->setIcon(fluentIcon(QStringLiteral("moon")));
    themeRibbonBtn_->setIconSize(QSize(20, 20));
    themeRibbonBtn_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    themeRibbonBtn_->setCheckable(true);
    themeRibbonBtn_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(themeRibbonBtn_, &QToolButton::clicked, this, [this](bool checked) {
        if (checked) {
            applyAppearanceChoice(settings_.documentNight() ? QStringLiteral("dark") : QStringLiteral("dark_ui"));
        } else {
            applyAppearanceChoice(QStringLiteral("light"));
        }
    });
    connect(themeRibbonBtn_, &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        if (appearanceMenu_) {
            appearanceMenu_->exec(themeRibbonBtn_->mapToGlobal(pos));
        }
    });
    commandBar_->addWidget(themeRibbonBtn_);

    commandBar_->addSeparator();
    commandBar_->addAction(handAct_);
    commandBar_->addAction(selectToolAct_);
    commandBar_->addSeparator();
    commandBar_->addAction(rotateCcwAct_);
    commandBar_->addAction(rotateCwAct_);
    commandBar_->addAction(searchAct_);
    commandBar_->addSeparator();
    commandBar_->addAction(favAct_);
    commandBar_->addSeparator();

    sidebarRibbonBtn_ = new QToolButton(commandBar_);
    sidebarRibbonBtn_->setObjectName(QStringLiteral("sidebarRibbonButton"));
    sidebarRibbonBtn_->setText(trKo("왼쪽 패널"));
    sidebarRibbonBtn_->setAccessibleName(trKo("왼쪽 패널"));
    sidebarRibbonBtn_->setToolTip(trKo("왼쪽 패널"));
    sidebarRibbonBtn_->setIcon(fluentIcon(QStringLiteral("sidebar_left")));
    sidebarRibbonBtn_->setIconSize(QSize(20, 20));
    sidebarRibbonBtn_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    sidebarRibbonBtn_->setPopupMode(QToolButton::InstantPopup);
    sidebarRibbonBtn_->setMenu(sidebarMenu_);
    commandBar_->addWidget(sidebarRibbonBtn_);

    commandBar_->addAction(zoomInAct_);
    commandBar_->addAction(zoomOutAct_);
    commandBar_->addAction(fitWidthAct_);
    commandBar_->addAction(fitPageAct_);
    commandBar_->addAction(twoPageAct_);
    commandBar_->addAction(scrollModeRibbonAct_);
    commandBar_->addSeparator();
    commandBar_->addAction(presentationAct_);
    commandBar_->addAction(fullAct_);
    commandBar_->addSeparator();
    commandBar_->addAction(openEditorAct_);

    stack_ = new QStackedWidget(this);
    homePage_ = new HomePage(&settings_, smokeMode_, stack_);
    connect(homePage_, &HomePage::openFileDialogRequested, this, &MainWindow::onOpenDialog);
    connect(homePage_, &HomePage::openPathRequested, this, [this](const QString& path) {
        openDocument(path);
    });
    connect(homePage_, &HomePage::backToDocumentRequested, this, &MainWindow::showTabs);
    connect(homePage_, &HomePage::openEditorRequested, this, [this]() {
        openEditor();
    });

    tabs_ = new DocumentTabs(captionTabBar_, stack_);
    tabs_->setTabsClosable(true);
    tabs_->setMovable(true);
    tabs_->setDocumentMode(true);
    connect(tabs_, &DocumentTabs::tabCloseRequested, this, &MainWindow::onCloseTab);
    connect(tabs_, &DocumentTabs::currentChanged, this, &MainWindow::onCurrentTabChanged);
    connect(tabs_, &DocumentTabs::tabActivated, this, [this](int) { showTabs(); });

    stack_->addWidget(homePage_);
    stack_->addWidget(tabs_);
    stack_->setCurrentWidget(homePage_);
    setCentralWidget(stack_);

    auto* escShortcut = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    escShortcut->setContext(Qt::WindowShortcut);
    connect(escShortcut, &QShortcut::activated, this, [this]() {
        if (presentationActive_) {
            togglePresentationMode();
            return;
        }
        if (isFullScreen()) {
            toggleFullScreenMode();
            return;
        }
        if (pageJumpEdit_ && pageJumpEdit_->hasFocus()) {
            if (auto* tab = currentTab()) {
                if (tab->canvas()->hasDocument()) {
                    pageJumpEdit_->setText(QString::number(tab->canvas()->currentPage() + 1));
                }
                tab->canvas()->setFocus(Qt::OtherFocusReason);
            } else {
                pageJumpEdit_->clearFocus();
            }
            return;
        }
        if (auto* tab = currentTab()) {
            if (tab->isSearchOpen()) {
                tab->closeSearch();
            } else {
                tab->canvas()->clearSelection();
            }
        }
    });

    fullscreenExitShortcut_ = new QShortcut(QKeySequence(Qt::Key_F11), this);
    fullscreenExitShortcut_->setContext(Qt::WindowShortcut);
    fullscreenExitShortcut_->setEnabled(false);
    connect(fullscreenExitShortcut_, &QShortcut::activated, this, &MainWindow::toggleFullScreenMode);

    presentationExitShortcut_ = new QShortcut(QKeySequence(Qt::Key_F5), this);
    presentationExitShortcut_->setContext(Qt::WindowShortcut);
    presentationExitShortcut_->setEnabled(false);
    connect(presentationExitShortcut_, &QShortcut::activated, this, &MainWindow::togglePresentationMode);

    renderDiagLabel_ = new QLabel(this);
    renderDiagLabel_->setProperty("role", QStringLiteral("secondary"));
    renderDiagLabel_->setVisible(false);

    pageJumpBox_ = new QWidget(this);
    auto* pageJumpLayout = new QHBoxLayout(pageJumpBox_);
    pageJumpLayout->setContentsMargins(2, 0, 2, 0);
    pageJumpLayout->setSpacing(2);

    pageJumpEdit_ = new QLineEdit(pageJumpBox_);
    pageJumpValidator_ = new QIntValidator(1, 999999, this);
    pageJumpEdit_->setValidator(pageJumpValidator_);
    pageJumpEdit_->setFixedSize(48, 22);
    pageJumpEdit_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    pageJumpEdit_->setToolTip(QStringLiteral("페이지 번호를 입력하고 Enter를 누르면 바로 이동합니다 (Ctrl+G)"));
    pageJumpEdit_->installEventFilter(this);
    pageJumpEdit_->setVisible(false);
    connect(pageJumpEdit_, &QLineEdit::returnPressed, this, [this]() {
        auto* tab = currentTab();
        if (!tab || !tab->canvas()->hasDocument()) return;
        const int count = tab->canvas()->pageCount();
        bool ok = false;
        const int parsed = pageJumpEdit_->text().trimmed().toInt(&ok);
        if (!ok || count <= 0) {
            pageJumpEdit_->setText(QString::number(tab->canvas()->currentPage() + 1));
            tab->canvas()->setFocus(Qt::OtherFocusReason);
            return;
        }
        const int clamped = std::clamp(parsed, 1, count);
        tab->goToPageWithHistory(clamped - 1);
        pageJumpEdit_->setText(QString::number(clamped));
        tab->canvas()->setFocus(Qt::OtherFocusReason);
    });

    pageTotalLabel_ = new QLabel(QStringLiteral(""), pageJumpBox_);
    pageJumpLayout->addWidget(pageJumpEdit_);
    pageJumpLayout->addWidget(pageTotalLabel_);

    zoomBox_ = new QWidget(this);
    zoomBox_->setObjectName(QStringLiteral("statusZoomBox"));
    auto* zoomLayout = new QHBoxLayout(zoomBox_);
    zoomLayout->setContentsMargins(0, 0, 0, 0);
    zoomLayout->setSpacing(2);

    zoomStepOutBtn_ = new QToolButton(zoomBox_);
    zoomStepOutBtn_->setIcon(fluentIcon(QStringLiteral("minus"), QColor(), 12));
    zoomStepOutBtn_->setIconSize(QSize(12, 12));
    zoomStepOutBtn_->setAutoRepeat(true);
    zoomStepOutBtn_->setFixedSize(22, 22);
    zoomStepOutBtn_->setCursor(Qt::PointingHandCursor);
    zoomStepOutBtn_->setToolTip(QStringLiteral("축소 (-1%)"));

    zoomSpin_ = new QSpinBox(zoomBox_);
    zoomSpin_->setRange(25, 3200);
    zoomSpin_->setSingleStep(1);
    zoomSpin_->setSuffix(QStringLiteral("%"));
    zoomSpin_->setButtonSymbols(QAbstractSpinBox::NoButtons);
    zoomSpin_->setAlignment(Qt::AlignCenter);
    zoomSpin_->setKeyboardTracking(false);
    zoomSpin_->setFixedSize(56, 22);
    zoomSpin_->setValue(100);
    zoomSpin_->setToolTip(QStringLiteral("화면의 물리 DPI 기준으로 1% 단위로 확대·축소합니다"));
    connect(zoomSpin_, qOverload<int>(&QSpinBox::valueChanged), this, [this](int val) {
        if (auto* tab = currentTab()) {
            tab->canvas()->setZoom(static_cast<double>(val) / 100.0);
            tab->canvas()->setFocus(Qt::OtherFocusReason);
        }
    });

    zoomStepInBtn_ = new QToolButton(zoomBox_);
    zoomStepInBtn_->setIcon(fluentIcon(QStringLiteral("plus"), QColor(), 12));
    zoomStepInBtn_->setIconSize(QSize(12, 12));
    zoomStepInBtn_->setAutoRepeat(true);
    zoomStepInBtn_->setFixedSize(22, 22);
    zoomStepInBtn_->setCursor(Qt::PointingHandCursor);
    zoomStepInBtn_->setToolTip(QStringLiteral("확대 (+1%)"));

    connect(zoomStepOutBtn_, &QToolButton::clicked, zoomSpin_, &QSpinBox::stepDown);
    connect(zoomStepInBtn_, &QToolButton::clicked, zoomSpin_, &QSpinBox::stepUp);

    zoomLayout->addWidget(zoomStepOutBtn_);
    zoomLayout->addWidget(zoomSpin_);
    zoomLayout->addWidget(zoomStepInBtn_);

    statusBar()->addPermanentWidget(renderDiagLabel_);
    statusBar()->addPermanentWidget(pageJumpBox_);
    statusBar()->addPermanentWidget(zoomBox_);
}

void MainWindow::buildMenus() {
    menuBar_ = new QMenuBar(chrome_);

    QMenu* fileMenu = menuBar_->addMenu(trKo("파일(&F)"));
    fileMenu->addAction(reopenTabAct_);
    fileMenu->addAction(openAct_);
    fileMenu->addAction(newTabAct_);
    fileMenu->addAction(newWindowAct_);
    fileMenu->addAction(annotSaveAct_);
    fileMenu->addAction(annotSaveAsAct_);
    fileMenu->addAction(printAct_);
    exportPdfAct_ = fileMenu->addAction(fluentIcon(QStringLiteral("save")), QStringLiteral("PDF로 내보내기..."));
    connect(exportPdfAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) tab->exportHancomPdf();
    });
    fileMenu->addSeparator();
    recentMenu_ = fileMenu->addMenu(fluentIcon(QStringLiteral("recent")), trKo("최근 파일"));
    recentMenu_->setToolTipsVisible(true);
    connect(recentMenu_, &QMenu::aboutToShow, this, &MainWindow::rebuildRecentMenu);
    favMenu_ = fileMenu->addMenu(fluentIcon(QStringLiteral("star")), trKo("즐겨찾기"));
    favMenu_->setToolTipsVisible(true);
    connect(favMenu_, &QMenu::aboutToShow, this, &MainWindow::rebuildFavMenu);
    fileMenu->addAction(openEditorAct_);
    fileMenu->addAction(homeAct_);
    fileMenu->addSeparator();
    fileMenu->addAction(openLocationAct_);
    fileMenu->addAction(preferencesAct_);
    fileMenu->addSeparator();
    fileMenu->addAction(closeTabAct_);
    fileMenu->addAction(quitAct_);

    QMenu* editMenu = menuBar_->addMenu(trKo("편집(&E)"));
    editMenu->addAction(openEditorAct_);
    editMenu->addSeparator();
    editMenu->addAction(annotUndoAct_);
    editMenu->addAction(annotRedoAct_);
    editMenu->addSeparator();
    editMenu->addAction(copyAct_);
    editMenu->addAction(copyReadingOrderAct_);
    editMenu->addAction(selectAllAct_);
    editMenu->addSeparator();
    editMenu->addAction(highlightAct_);
    editMenu->addAction(noteAct_);
    editMenu->addAction(signStampAct_);
    editMenu->addAction(formHighlightAct_);
    editMenu->addAction(annotManagerAct_);
    annotSidecarAct_ = editMenu->addAction(trKo("원본 PDF 비수정 주석 보관 (사이드카 자동저장)"));
    annotSidecarAct_->setCheckable(true);
    annotSidecarAct_->setChecked(settings_.annotationSidecarAutosave());
    connect(annotSidecarAct_, &QAction::toggled, this, [this](bool on) {
        if (!smokeMode_) settings_.setAnnotationSidecarAutosave(on);
        for (int i = 0; i < tabs_->count(); ++i) {
            if (auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(i))) {
                tab->setAnnotationSidecarMode(on);
            }
        }
    });
    editMenu->addAction(addBookmarkAct_);
    editMenu->addSeparator();
    editMenu->addAction(searchAct_);
    editMenu->addAction(findNextAct_);
    editMenu->addAction(findPrevAct_);

    QMenu* viewMenu = menuBar_->addMenu(trKo("보기(&V)"));

    QMenu* zoomMenu = viewMenu->addMenu(fluentIcon(QStringLiteral("zoom_in")), QStringLiteral("확대 / 축소"));
    zoomMenu->addAction(zoomInAct_);
    zoomMenu->addAction(zoomOutAct_);
    zoomMenu->addAction(zoomInFineAct_);
    zoomMenu->addAction(zoomOutFineAct_);
    zoomMenu->addSeparator();
    zoomMenu->addAction(fitWidthAct_);
    zoomMenu->addAction(fitPageAct_);
    zoomMenu->addAction(actualSizeAct_);

    QMenu* navMenu = viewMenu->addMenu(fluentIcon(QStringLiteral("pages")), trKo("페이지 이동"));
    navMenu->addAction(gotoPageAct_);
    navMenu->addAction(prevAct_);
    navMenu->addAction(nextAct_);
    navMenu->addSeparator();
    navMenu->addAction(backViewAct_);
    navMenu->addAction(forwardViewAct_);

    QMenu* layoutMenu = viewMenu->addMenu(fluentIcon(QStringLiteral("two_page")), QStringLiteral("페이지 배치 · 회전"));
    scrollModeGroup_ = new QActionGroup(layoutMenu);
    scrollModeGroup_->setExclusive(true);
    scrollContinuousAct_ = layoutMenu->addAction(QStringLiteral("연속 스크롤 (부드럽게 연결)"));
    scrollSingleAct_ = layoutMenu->addAction(QStringLiteral("페이지별 보기 (한 페이지씩)"));
    for (QAction* act : {scrollContinuousAct_, scrollSingleAct_}) {
        act->setCheckable(true);
        scrollModeGroup_->addAction(act);
    }
    connect(scrollContinuousAct_, &QAction::triggered, this, [this]() { selectPageScrollMode(QStringLiteral("continuous")); });
    connect(scrollSingleAct_, &QAction::triggered, this, [this]() { selectPageScrollMode(QStringLiteral("single")); });
    connect(layoutMenu, &QMenu::aboutToShow, this, [this]() {
        const QString mode = settings_.pageScrollMode();
        scrollContinuousAct_->setChecked(mode != QStringLiteral("single"));
        scrollSingleAct_->setChecked(mode == QStringLiteral("single"));
    });
    layoutMenu->addSeparator();
    layoutMenu->addAction(twoPageAct_);
    layoutMenu->addSeparator();
    layoutMenu->addAction(rotateCcwAct_);
    layoutMenu->addAction(rotateCwAct_);

    viewMenu->addSeparator();

    sidebarMenu_ = viewMenu->addMenu(fluentIcon(QStringLiteral("sidebar_left")), trKo("왼쪽 패널"));
    sidebarGroup_ = new QActionGroup(sidebarMenu_);
    sidebarGroup_->setExclusive(true);
    sidebarNoneAct_ = sidebarMenu_->addAction(fluentIcon(QStringLiteral("close")), trKo("없음"));
    sidebarThumbAct_ = sidebarMenu_->addAction(fluentIcon(QStringLiteral("pages")), trKo("페이지 미리보기"));
    sidebarPagesAct_ = sidebarMenu_->addAction(fluentIcon(QStringLiteral("pages")), QStringLiteral("페이지 번호 목록"));
    sidebarBookmarkAct_ = sidebarMenu_->addAction(fluentIcon(QStringLiteral("notes")), trKo("책갈피"));
    sidebarSearchAct_ = sidebarMenu_->addAction(fluentIcon(QStringLiteral("search")), QStringLiteral("찾기"));
    for (QAction* act : {sidebarNoneAct_, sidebarThumbAct_, sidebarPagesAct_, sidebarBookmarkAct_, sidebarSearchAct_}) {
        act->setCheckable(true);
        sidebarGroup_->addAction(act);
    }
    connect(sidebarNoneAct_, &QAction::triggered, this, [this]() { selectSidebarMode(QStringLiteral("none")); });
    connect(sidebarThumbAct_, &QAction::triggered, this, [this]() { selectSidebarMode(QStringLiteral("thumbnails")); });
    connect(sidebarPagesAct_, &QAction::triggered, this, [this]() { selectSidebarMode(QStringLiteral("pages")); });
    connect(sidebarBookmarkAct_, &QAction::triggered, this, [this]() { selectSidebarMode(QStringLiteral("bookmarks")); });
    connect(sidebarSearchAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->openSearch();
        }
    });
    connect(sidebarMenu_, &QMenu::aboutToShow, this, [this]() {
        const QString mode = currentTab() ? currentTab()->sidebarMode() : settings_.sidebarMode();
        sidebarNoneAct_->setChecked(mode == QStringLiteral("none"));
        sidebarThumbAct_->setChecked(mode == QStringLiteral("thumbnails"));
        sidebarPagesAct_->setChecked(mode == QStringLiteral("pages"));
        sidebarBookmarkAct_->setChecked(mode == QStringLiteral("bookmarks"));
        sidebarSearchAct_->setChecked(mode == QStringLiteral("search"));
    });
    sidebarMenu_->addSeparator();
    sidebarMenu_->addAction(sidebarCycleAct_);

    QMenu* toolModeMenu = viewMenu->addMenu(fluentIcon(QStringLiteral("text_select")), QStringLiteral("마우스 도구"));
    toolModeMenu->addAction(selectToolAct_);
    toolModeMenu->addAction(handAct_);

    commandBarToggleAct_ = viewMenu->addAction(fluentIcon(QStringLiteral("settings")), trKo("명령 모음"));
    commandBarToggleAct_->setCheckable(true);
    commandBarToggleAct_->setChecked(!commandBarUserHidden_);
    connect(commandBarToggleAct_, &QAction::toggled, this, [this](bool visible) {
        commandBarUserHidden_ = !visible;
        syncToolbar();
    });

    viewMenu->addSeparator();

    appearanceMenu_ = viewMenu->addMenu(fluentIcon(QStringLiteral("moon")), QStringLiteral("다크 모드"));
    themeGroup_ = new QActionGroup(appearanceMenu_);
    themeGroup_->setExclusive(true);
    themeSystemAct_ = appearanceMenu_->addAction(QStringLiteral("Windows 설정 따름"));
    themeLightAct_ = appearanceMenu_->addAction(QStringLiteral("라이트 모드"));
    themeDarkDocAct_ = appearanceMenu_->addAction(QStringLiteral("다크 모드 (문서 포함)"));
    themeDarkUiAct_ = appearanceMenu_->addAction(QStringLiteral("다크 모드 (문서 제외)"));
    for (QAction* act : {themeSystemAct_, themeLightAct_, themeDarkDocAct_, themeDarkUiAct_}) {
        act->setCheckable(true);
        themeGroup_->addAction(act);
    }
    connect(themeSystemAct_, &QAction::triggered, this, [this]() { applyAppearanceChoice(QStringLiteral("system")); });
    connect(themeLightAct_, &QAction::triggered, this, [this]() { applyAppearanceChoice(QStringLiteral("light")); });
    connect(themeDarkDocAct_, &QAction::triggered, this, [this]() { applyAppearanceChoice(QStringLiteral("dark")); });
    connect(themeDarkUiAct_, &QAction::triggered, this, [this]() { applyAppearanceChoice(QStringLiteral("dark_ui")); });
    connect(appearanceMenu_, &QMenu::aboutToShow, this, &MainWindow::syncAppearanceActions);

    QMenu* displayMenu = viewMenu->addMenu(fluentIcon(QStringLiteral("settings")), QStringLiteral("표시 및 렌더링"));

    QMenu* rendererMenu = displayMenu->addMenu(fluentIcon(QStringLiteral("cpu")), trKo("화면 렌더러"));
    rendererGroup_ = new QActionGroup(rendererMenu);
    rendererGroup_->setExclusive(true);
    renderAutoAct_ = rendererMenu->addAction(trKo("자동 (권장)"));
    renderGpuAct_ = rendererMenu->addAction(QStringLiteral("GPU"));
    renderCpuAct_ = rendererMenu->addAction(QStringLiteral("CPU"));
    for (QAction* act : {renderAutoAct_, renderGpuAct_, renderCpuAct_}) {
        act->setCheckable(true);
        rendererGroup_->addAction(act);
    }
    connect(renderAutoAct_, &QAction::triggered, this, [this]() { selectRenderBackend(QStringLiteral("auto")); });
    connect(renderGpuAct_, &QAction::triggered, this, [this]() { selectRenderBackend(QStringLiteral("gpu")); });
    connect(renderCpuAct_, &QAction::triggered, this, [this]() { selectRenderBackend(QStringLiteral("cpu")); });
    rendererMenu->addSeparator();
    renderDiagAct_ = rendererMenu->addAction(trKo("렌더링 진단"));
    renderDiagAct_->setCheckable(true);
    renderDiagAct_->setChecked(settings_.renderDiagnostics());
    renderDiagAct_->setToolTip(QStringLiteral("현재 페이지의 실제 렌더링 경로와 CPU 폴백 사유를 표시합니다."));
    connect(renderDiagAct_, &QAction::toggled, this, [this](bool on) {
        if (!smokeMode_) {
            settings_.setRenderDiagnostics(on);
        }
        syncToolbar();
    });
    copyDiagAct_ = rendererMenu->addAction(QStringLiteral("렌더링 진단 정보 복사"));
    connect(copyDiagAct_, &QAction::triggered, this, [this]() {
        auto* tab = currentTab();
        const QString report = tab
            ? QStringLiteral("파일: %1\n페이지: %2/%3\n렌더러: %4\n어댑터: %5\n폴백 사유: %6")
                  .arg(QFileInfo(tab->displayPath()).fileName())
                  .arg(tab->canvas()->currentPage() + 1)
                  .arg(tab->canvas()->pageCount())
                  .arg(tab->canvas()->activeRenderDeviceLabel())
                  .arg(tab->canvas()->adapterName())
                  .arg(tab->canvas()->currentPageFallbackReason().isEmpty()
                           ? trKo("없음")
                           : tab->canvas()->currentPageFallbackReason())
            : QStringLiteral("열린 문서 없음");
        if (auto* cb = QApplication::clipboard()) cb->setText(report);
        statusBar()->showMessage(QStringLiteral("렌더링 진단 정보를 복사했습니다."), 3000);
    });
    connect(rendererMenu, &QMenu::aboutToShow, this, [this]() {
        const QString backend = settings_.renderBackend();
        renderAutoAct_->setChecked(backend == QStringLiteral("auto"));
        renderGpuAct_->setChecked(backend == QStringLiteral("gpu"));
        renderCpuAct_->setChecked(backend == QStringLiteral("cpu"));
        renderDiagAct_->blockSignals(true);
        renderDiagAct_->setChecked(settings_.renderDiagnostics());
        renderDiagAct_->blockSignals(false);
    });

    QMenu* cacheMenu = displayMenu->addMenu(fluentIcon(QStringLiteral("settings")), trKo("캐시 설정"));
    QMenu* memCacheMenu = cacheMenu->addMenu(trKo("렌더 메모리 캐시"));
    renderCacheGroup_ = new QActionGroup(memCacheMenu);
    renderCacheGroup_->setExclusive(true);
    for (const int mb : {0, 256, 512, 1024, 2048}) {
        const QString label = (mb == 0) ? trKo("자동 (기본값)") : QStringLiteral("%1 MB").arg(mb);
        QAction* act = memCacheMenu->addAction(label);
        act->setCheckable(true);
        renderCacheGroup_->addAction(act);
        renderCacheActs_.insert(mb, act);
        connect(act, &QAction::triggered, this, [this, mb]() { applyRenderCacheSetting(mb); });
    }
    QMenu* diskCacheMenu = cacheMenu->addMenu(trKo("디스크 캐시"));
    diskCacheGroup_ = new QActionGroup(diskCacheMenu);
    diskCacheGroup_->setExclusive(true);
    for (const int mb : {0, 256, 512, 1024, 2048}) {
        const QString label = (mb == 0) ? trKo("사용 안 함") : QStringLiteral("%1 MB").arg(mb);
        QAction* act = diskCacheMenu->addAction(label);
        act->setCheckable(true);
        diskCacheGroup_->addAction(act);
        diskCacheActs_.insert(mb, act);
        connect(act, &QAction::triggered, this, [this, mb]() {
            if (!smokeMode_) settings_.setDiskCacheMb(mb);
            applySceneDiskCacheSetting();
            statusBar()->showMessage(
                mb == 0 ? trKo("디스크 캐시를 껐습니다.")
                        : trKo("디스크 캐시 한도를 %1 MB로 변경했습니다.").arg(mb),
                3000);
        });
    }
    connect(cacheMenu, &QMenu::aboutToShow, this, [this]() {
        const int rc = settings_.renderCacheMb();
        for (auto it = renderCacheActs_.cbegin(); it != renderCacheActs_.cend(); ++it) {
            it.value()->setChecked(it.key() == rc);
        }
        const int dc = settings_.diskCacheMb();
        for (auto it = diskCacheActs_.cbegin(); it != diskCacheActs_.cend(); ++it) {
            it.value()->setChecked(it.key() == dc);
        }
    });

    auto* colors = displayMenu->addMenu(fluentIcon(QStringLiteral("magic_wand")), QStringLiteral("표시 색상"));
    auto* groupColors = new QActionGroup(colors);
    for (const QString mode : {QString("cmyk"),QString("rgb"),QString("auto")}) {
        auto* item=colors->addAction(mode=="auto" ? QStringLiteral("문서에 따라") : mode.toUpper());
        item->setCheckable(true);
        groupColors->addAction(item);
        item->setChecked(settings_.displayColor()==mode);
        connect(item,&QAction::triggered,this,[this,mode] {
            settings_.setDisplayColor(mode);
            for(int i=0;i<tabs_->count();++i) {
                if(auto* tab=qobject_cast<ReaderTab*>(tabs_->widget(i))) {
                    tab->canvas()->setDisplayColor(mode);
                    tabs_->setTabText(i,tab->tabTitle(settings_.tabBadgeMode()));
                }
            }
        });
    }
    QMenu* badgeMenu = displayMenu->addMenu(fluentIcon(QStringLiteral("info")), QStringLiteral("탭 상태 표시"));
    tabBadgeGroup_ = new QActionGroup(badgeMenu);
    tabBadgeGroup_->setExclusive(true);
    badgeColorDeviceAct_ = badgeMenu->addAction(QStringLiteral("색 공간 / 렌더러 (RGB/GPU, CMYK/GPU)"));
    badgeColorAct_ = badgeMenu->addAction(QStringLiteral("색 공간만 (RGB, CMYK)"));
    badgeDeviceAct_ = badgeMenu->addAction(QStringLiteral("렌더러만 (GPU, CPU)"));
    badgeModeDeviceAct_ = badgeMenu->addAction(QStringLiteral("모드 / 렌더러 (읽기/GPU)"));
    badgeNoneAct_ = badgeMenu->addAction(QStringLiteral("끄기"));
    for (QAction* act : {badgeColorDeviceAct_, badgeColorAct_, badgeDeviceAct_, badgeModeDeviceAct_, badgeNoneAct_}) {
        act->setCheckable(true);
        tabBadgeGroup_->addAction(act);
    }
    connect(badgeColorDeviceAct_, &QAction::triggered, this, [this]() { selectTabBadgeMode(QStringLiteral("color_device")); });
    connect(badgeColorAct_, &QAction::triggered, this, [this]() { selectTabBadgeMode(QStringLiteral("color")); });
    connect(badgeDeviceAct_, &QAction::triggered, this, [this]() { selectTabBadgeMode(QStringLiteral("device")); });
    connect(badgeModeDeviceAct_, &QAction::triggered, this, [this]() { selectTabBadgeMode(QStringLiteral("mode_device")); });
    connect(badgeNoneAct_, &QAction::triggered, this, [this]() { selectTabBadgeMode(QStringLiteral("none")); });
    connect(badgeMenu, &QMenu::aboutToShow, this, [this]() {
        const QString mode = settings_.tabBadgeMode();
        badgeColorDeviceAct_->setChecked(mode == QStringLiteral("color_device"));
        badgeColorAct_->setChecked(mode == QStringLiteral("color"));
        badgeDeviceAct_->setChecked(mode == QStringLiteral("device"));
        badgeModeDeviceAct_->setChecked(mode == QStringLiteral("mode_device"));
        badgeNoneAct_->setChecked(mode == QStringLiteral("none"));
    });

    viewMenu->addSeparator();
    viewMenu->addAction(presentationAct_);
    viewMenu->addAction(fullAct_);

    QMenu* toolsMenu = menuBar_->addMenu(trKo("도구(&T)"));
    pageOrganizerAct_ = toolsMenu->addAction(fluentIcon(QStringLiteral("pages")), trKo("페이지 구성기..."));
    pageOrganizerAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_P));
    pageOrganizerAct_->setShortcutContext(Qt::WindowShortcut);
    pageOrganizerAct_->setToolTip(QStringLiteral("페이지 순서 변경·회전·병합(삽입)·추출·분할·삭제"));
    connect(pageOrganizerAct_, &QAction::triggered, this, [this]() {
        auto* tab = currentTab();
        if (!tab || !tab->canvas()->hasDocument() || tab->isHwpx()) return;
        showPageOrganizerDialog(this, tab->renderPdfPath(), tab->canvas()->pageCount(), darkTheme_, [tab]() {
            tab->reloadFromDiskPreservingView();
        });
    });
    fullOcrAct_ = toolsMenu->addAction(fluentIcon(QStringLiteral("search")), trKo("문서 OCR..."));
    fullOcrAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_R));
    fullOcrAct_->setShortcutContext(Qt::WindowShortcut);
    connect(fullOcrAct_, &QAction::triggered, this, [this]() {
        auto* tab = currentTab();
        if (!tab || !tab->canvas()->hasDocument() || tab->isHwpx()) return;
        if (showFullOcrDialog(this, tab->renderPdfPath(), tab->canvas()->pageCount(), tab->canvas()->currentPage())) {
            tab->reloadFromDiskPreservingView();
        }
    });
    toolsMenu->addSeparator();
    compressPdfAct_ = toolsMenu->addAction(QStringLiteral("PDF 압축..."));
    connect(compressPdfAct_, &QAction::triggered, this, [this]() {
        auto* tab = currentTab();
        const QString src = (tab && !tab->isHwpx()) ? tab->renderPdfPath() : QString();
        const QString out = showCompressPdfDialog(this, src);
        if (!out.isEmpty()) openDocument(out);
    });
    pdfToImagesAct_ = toolsMenu->addAction(QStringLiteral("PDF → 이미지..."));
    connect(pdfToImagesAct_, &QAction::triggered, this, [this]() {
        auto* tab = currentTab();
        const QString src = (tab && !tab->isHwpx()) ? tab->renderPdfPath() : QString();
        showPdfToImagesDialog(this, src, tab ? tab->canvas()->pageCount() : 0,
                              tab ? tab->canvas()->currentPage() : 0);
    });
    imagesToPdfAct_ = toolsMenu->addAction(QStringLiteral("이미지 → PDF..."));
    connect(imagesToPdfAct_, &QAction::triggered, this, [this]() {
        const QString out = showImagesToPdfDialog(this);
        if (!out.isEmpty()) openDocument(out);
    });
    toolsMenu->addSeparator();
    saveOptionsAct_ = toolsMenu->addAction(QStringLiteral("옵션 저장 / 이미지 PDF..."));
    connect(saveOptionsAct_, &QAction::triggered, this, [this]() {
        auto* tab = currentTab();
        if (!tab || !tab->canvas()->hasDocument() || tab->isHwpx()) return;
        const QString out = showSaveOptionsDialog(this, tab->renderPdfPath());
        if (!out.isEmpty()) openDocument(out);
    });

    QMenu* helpMenu = menuBar_->addMenu(trKo("도움말(&H)"));
    helpMenu->addAction(helpAct_);
    if (!embeddedMode_ && !isMsixPackagedShell()) {
        helpMenu->addAction(checkUpdateAct_);
    }
    helpMenu->addSeparator();
    helpMenu->addAction(licenseAct_);
    helpMenu->addAction(aboutAct_);

    chrome_->setMenuBar(menuBar_);
}

void MainWindow::rebuildRecentMenu() {
    if (!recentMenu_) return;
    recentMenu_->clear();
    const QStringList paths = settings_.recentFiles();
    if (paths.isEmpty()) {
        QAction* empty = recentMenu_->addAction(QStringLiteral("(최근 파일 없음)"));
        empty->setEnabled(false);
        return;
    }
    const int limit = std::min<int>(30, static_cast<int>(paths.size()));
    for (int i = 0; i < limit; ++i) {
        const QString& path = paths[i];
        const QFileInfo fi(path);
        const QString parentName = fi.dir().dirName();
        const QString label = parentName.isEmpty()
                                  ? fi.fileName()
                                  : QStringLiteral("%1 — %2").arg(fi.fileName(), parentName);
        QAction* act = recentMenu_->addAction(label);
        act->setToolTip(QDir::toNativeSeparators(path));
        connect(act, &QAction::triggered, this, [this, path]() { openDocument(path); });
    }
    recentMenu_->addSeparator();
    QAction* clearAct = recentMenu_->addAction(trKo("목록 지우기"));
    connect(clearAct, &QAction::triggered, this, [this]() {
        const QStringList all = settings_.recentFiles();
        for (const QString& p : all) {
            settings_.removeRecent(p);
        }
        homePage_->refresh();
    });
}

void MainWindow::rebuildFavMenu() {
    if (!favMenu_) return;
    favMenu_->clear();
    if (auto* tab = currentTab(); tab && !tab->displayPath().isEmpty()) {
        const QString curPath = tab->displayPath();
        const bool isFav = settings_.isFavorite(curPath);
        QAction* toggleCur = favMenu_->addAction(
            fluentIcon(isFav ? QStringLiteral("star_filled") : QStringLiteral("star")),
            isFav ? trKo("현재 파일을 즐겨찾기에서 제거")
                  : QStringLiteral("현재 파일을 즐겨찾기에 추가"));
        connect(toggleCur, &QAction::triggered, this, [this, curPath]() {
            settings_.toggleFavorite(curPath);
            homePage_->refresh();
            syncToolbar();
        });
        favMenu_->addSeparator();
    }
    QStringList paths = settings_.favorites();
    std::reverse(paths.begin(), paths.end());
    if (paths.isEmpty()) {
        QAction* empty = favMenu_->addAction(QStringLiteral("(즐겨찾기 없음)"));
        empty->setEnabled(false);
        return;
    }
    for (const QString& path : paths) {
        const QFileInfo fi(path);
        const QString parentName = fi.dir().dirName();
        const QString label = parentName.isEmpty()
                                  ? fi.fileName()
                                  : QStringLiteral("%1 — %2").arg(fi.fileName(), parentName);
        QAction* act = favMenu_->addAction(label);
        act->setToolTip(QDir::toNativeSeparators(path));
        connect(act, &QAction::triggered, this, [this, path]() { openDocument(path); });
    }
}

void MainWindow::applyAppearanceChoice(const QString& choice) {
    if (!smokeMode_) {
        if (choice == QStringLiteral("dark") || choice == QStringLiteral("dark_ui")) {
            settings_.setThemeMode(QStringLiteral("dark"));
            settings_.setDocumentNight(choice == QStringLiteral("dark"));
        } else {
            settings_.setThemeMode(choice);
        }
    }
    const QString mode = (choice == QStringLiteral("dark_ui")) ? QStringLiteral("dark") : choice;
    const bool dark = (mode == QStringLiteral("dark")) ||
                      (mode == QStringLiteral("system") && SettingsStore::isSystemDarkTheme());
    const bool docNight = (choice == QStringLiteral("dark")) ||
                          (choice == QStringLiteral("system") && dark && settings_.documentNight());

    darkTheme_ = dark;
    applyFluentTheme(qApp, dark);
    if (chrome_) {
        chrome_->applyTheme(dark);
    }
    homePage_->applyTheme(dark);
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(i))) {
            tab->applyTheme(dark, docNight);
        }
    }
    for (int i = editorWindows_.size() - 1; i >= 0; --i) {
        if (EditorWindow* ew = editorWindows_.at(i).data()) {
            ew->applyTheme(dark, docNight);
        } else {
            editorWindows_.removeAt(i);
        }
    }
    syncAppearanceActions();
    syncToolbar();
}

void MainWindow::syncAppearanceActions() {
    if (!themeGroup_) return;
    const QString mode = settings_.themeMode();
    if (mode == QStringLiteral("dark")) {
        (settings_.documentNight() ? themeDarkDocAct_ : themeDarkUiAct_)->setChecked(true);
    } else if (mode == QStringLiteral("light")) {
        themeLightAct_->setChecked(true);
    } else {
        themeSystemAct_->setChecked(true);
    }
    if (themeRibbonBtn_) {
        themeRibbonBtn_->blockSignals(true);
        themeRibbonBtn_->setChecked(darkTheme_);
        themeRibbonBtn_->blockSignals(false);
        const QString docLabel = settings_.documentNight() ? QStringLiteral("문서 포함") : QStringLiteral("문서 제외");
        themeRibbonBtn_->setToolTip(
            QStringLiteral("다크 모드 (%1). 우클릭하여 문서 포함/제외를 선택합니다.").arg(docLabel));
    }
}

void MainWindow::selectRenderBackend(const QString& mode) {
    QString effective = mode;
    if (mode == QStringLiteral("gpu")) {
        auto* active = activeCanvas();
        if (active && !active->isGpuHardwareAvailable()) {
            effective = QStringLiteral("cpu");
            statusBar()->showMessage(trKo("GPU 렌더러를 사용할 수 없어 CPU 모드로 유지합니다."), 4000);
        }
    }
    if (!smokeMode_) {
        settings_.setRenderBackend(effective);
    }
    cpuDefault_ = (effective == QStringLiteral("cpu"));
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(i))) {
            tab->canvas()->setCpuMode(cpuDefault_);
        }
    }
    for (int i = editorWindows_.size() - 1; i >= 0; --i) {
        if (auto* ed = editorWindows_.at(i).data()) {
            ed->setCpuMode(cpuDefault_);
        } else {
            editorWindows_.removeAt(i);
        }
    }
    syncToolbar();
}

void MainWindow::applyRenderCacheSetting(int mb) {
    const int clamped = std::max(0, mb);
    if (!smokeMode_) {
        settings_.setRenderCacheMb(clamped);
    }
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(i))) {
            tab->canvas()->setMemoryCacheLimitMb(clamped);
        }
    }
    statusBar()->showMessage(
        clamped == 0 ? trKo("렌더 메모리 캐시를 자동 모드로 설정했습니다.")
                     : trKo("렌더 메모리 캐시를 %1 MB로 적용했습니다.").arg(clamped),
        3000);
}

void MainWindow::selectTabBadgeMode(const QString& mode) {
    if (!smokeMode_) {
        settings_.setTabBadgeMode(mode);
    }
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(i))) {
            tabs_->setTabText(i, tab->tabTitle(mode));
        }
    }
}

void MainWindow::selectPageScrollMode(const QString& mode) {
    const QString normalized = (mode.toLower() == QStringLiteral("single"))
                                   ? QStringLiteral("single")
                                   : QStringLiteral("continuous");
    if (!smokeMode_) {
        settings_.setPageScrollMode(normalized);
    }
    const bool continuous = (normalized != QStringLiteral("single"));
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(i))) {
            tab->canvas()->setContinuousScroll(continuous);
        }
    }
    syncToolbar();
}

void MainWindow::selectSidebarMode(const QString& mode, bool persist) {
    if (persist && !smokeMode_ && mode != QStringLiteral("search")) {
        settings_.setSidebarMode(mode);
    }
    if (auto* tab = currentTab()) {
        tab->setSidebarMode(mode);
    }
    syncToolbar();
}

void MainWindow::cycleSidebarMode() {
    auto* tab = currentTab();
    const QString cur = tab ? tab->sidebarMode() : settings_.sidebarMode();
    QString next = QStringLiteral("thumbnails");
    if (cur == QStringLiteral("thumbnails")) {
        next = QStringLiteral("bookmarks");
    } else if (cur == QStringLiteral("bookmarks")) {
        next = QStringLiteral("none");
    }
    selectSidebarMode(next, true);
}

void MainWindow::toggleFullScreenMode() {
    if (presentationActive_) {
        togglePresentationMode();
        return;
    }
    if (isFullScreen()) {
        showNormal();
    } else {
        showFullScreen();
    }
    const bool full = isFullScreen();
    if (chrome_) {
        chrome_->setVisible(!full);
    }
    if (fullscreenExitShortcut_) {
        fullscreenExitShortcut_->setEnabled(full);
    }
    syncToolbar();
}

void MainWindow::togglePresentationMode() {
    ReaderTab* tab = currentTab();
    if (!presentationActive_) {
        if (!tab || !tab->canvas()->hasDocument()) return;
        presentationActive_ = true;
        presentationPrevFullscreen_ = isFullScreen();
        presentationPrevMaximized_ = isMaximized();
        presentationPrevPage_ = tab->canvas()->currentPage();
        presentationPrevZoom_ = tab->canvas()->zoom();
        presentationPrevScrollX_ = tab->canvas()->scrollX();
        presentationPrevScrollY_ = tab->canvas()->scrollY();
        presentationPrevSidebar_ = tab->sidebarMode();

        tab->setPresentationChromeHidden(true);
        if (chrome_) chrome_->setVisible(false);
        commandBar_->setVisible(false);
        statusBar()->setVisible(false);
        showFullScreen();
        tab->canvas()->setFocus(Qt::OtherFocusReason);

        QPointer<ReaderTab> targetTab(tab);
        QTimer::singleShot(0, this, [this, targetTab]() {
            if (presentationActive_ && targetTab && currentTab() == targetTab &&
                targetTab->canvas()->hasDocument()) {
                targetTab->canvas()->fitPage();
                targetTab->canvas()->setFocus(Qt::OtherFocusReason);
            }
        });
    } else {
        presentationActive_ = false;
        if (presentationPrevFullscreen_) {
            showFullScreen();
        } else if (presentationPrevMaximized_) {
            showMaximized();
        } else {
            showNormal();
        }
        if (chrome_) chrome_->setVisible(!isFullScreen());
        if (fullscreenExitShortcut_) {
            fullscreenExitShortcut_->setEnabled(isFullScreen());
        }
        if (tab) {
            tab->setPresentationChromeHidden(false);
            tab->setSidebarMode(presentationPrevSidebar_);
        }
    }
    if (presentationExitShortcut_) {
        presentationExitShortcut_->setEnabled(presentationActive_);
    }
    syncToolbar();
    if (!presentationActive_ && tab) {
        QPointer<ReaderTab> targetTab(tab);
        const int prevPage = presentationPrevPage_;
        const double prevZoom = presentationPrevZoom_;
        const double prevScrollX = presentationPrevScrollX_;
        const double prevScrollY = presentationPrevScrollY_;
        QTimer::singleShot(0, this, [this, targetTab, prevPage, prevZoom, prevScrollX, prevScrollY]() {
            if (presentationActive_ || !targetTab || !targetTab->canvas()->hasDocument()) return;
            Dx12Canvas* c = targetTab->canvas();
            if (c->currentPage() == prevPage) {
                c->applyViewState(prevPage, prevZoom, prevScrollX, prevScrollY,
                                  c->isTwoPageMode(), c->viewRotation());
            } else {
                c->setZoom(prevZoom);
            }
            c->update();
        });
    }
}

void MainWindow::revealInExplorer(const QString& path) {
    const QString native = QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath());
    if (QFileInfo::exists(native)) {
        QProcess::startDetached(QStringLiteral("explorer.exe"),
                                {QStringLiteral("/select,"), native});
    } else {
        QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(native).absolutePath()));
    }
}

void MainWindow::showPreferencesDialog() {
    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("Leaflet 환경설정"));
    dlg.resize(560, 560);

    auto* outer = new QVBoxLayout(&dlg);
    outer->setContentsMargins(16, 16, 16, 14);
    outer->setSpacing(12);

    auto* scroll = new QScrollArea(&dlg);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);

    auto* body = new QWidget(scroll);
    auto* bodyLayout = new QVBoxLayout(body);
    bodyLayout->setContentsMargins(0, 0, 8, 0);
    bodyLayout->setSpacing(12);

    // 1. 보기 및 읽기
    auto* viewGroup = new QGroupBox(QStringLiteral("보기 및 읽기"), body);
    auto* viewForm = new QFormLayout(viewGroup);
    viewForm->setSpacing(10);

    auto* themeCombo = new QComboBox(viewGroup);
    themeCombo->addItem(QStringLiteral("Windows 설정 따름"), QStringLiteral("system"));
    themeCombo->addItem(QStringLiteral("라이트 모드"), QStringLiteral("light"));
    themeCombo->addItem(QStringLiteral("다크 모드 (문서 포함)"), QStringLiteral("dark"));
    themeCombo->addItem(QStringLiteral("다크 모드 (문서 제외)"), QStringLiteral("dark_ui"));
    const QString curTheme = settings_.themeMode();
    const QString curThemeChoice = (curTheme == QStringLiteral("dark") && !settings_.documentNight())
                                       ? QStringLiteral("dark_ui")
                                       : curTheme;
    const int themeIdx = themeCombo->findData(curThemeChoice);
    themeCombo->setCurrentIndex(themeIdx >= 0 ? themeIdx : 0);
    viewForm->addRow(QStringLiteral("테마"), themeCombo);

    auto* scrollCombo = new QComboBox(viewGroup);
    scrollCombo->addItem(QStringLiteral("연속 스크롤 (부드럽게 연결)"), QStringLiteral("continuous"));
    scrollCombo->addItem(QStringLiteral("페이지별 보기 (한 페이지씩)"), QStringLiteral("single"));
    scrollCombo->setCurrentIndex(settings_.pageScrollMode() == QStringLiteral("single") ? 1 : 0);
    viewForm->addRow(QStringLiteral("페이지 넘김 방식"), scrollCombo);

    auto* sidebarCombo = new QComboBox(viewGroup);
    sidebarCombo->addItem(trKo("페이지 미리보기"), QStringLiteral("thumbnails"));
    sidebarCombo->addItem(trKo("책갈피"), QStringLiteral("bookmarks"));
    sidebarCombo->addItem(QStringLiteral("표시 안 함"), QStringLiteral("none"));
    const int sbIdx = sidebarCombo->findData(settings_.sidebarMode());
    sidebarCombo->setCurrentIndex(sbIdx >= 0 ? sbIdx : 0);
    viewForm->addRow(QStringLiteral("왼쪽 패널 기본값"), sidebarCombo);

    auto* badgeCombo = new QComboBox(viewGroup);
    badgeCombo->addItem(QStringLiteral("색 공간 / 렌더러 (RGB/GPU, CMYK/GPU)"), QStringLiteral("color_device"));
    badgeCombo->addItem(QStringLiteral("색 공간만 (RGB, CMYK)"), QStringLiteral("color"));
    badgeCombo->addItem(QStringLiteral("렌더러만 (GPU, CPU)"), QStringLiteral("device"));
    badgeCombo->addItem(QStringLiteral("모드 / 렌더러 (읽기/GPU)"), QStringLiteral("mode_device"));
    badgeCombo->addItem(QStringLiteral("끄기"), QStringLiteral("none"));
    const int badgeIdx = badgeCombo->findData(settings_.tabBadgeMode());
    badgeCombo->setCurrentIndex(badgeIdx >= 0 ? badgeIdx : 0);
    viewForm->addRow(QStringLiteral("탭 상태 표시"), badgeCombo);
    bodyLayout->addWidget(viewGroup);

    // 2. 화면 렌더러 및 성능
    auto* perfGroup = new QGroupBox(QStringLiteral("화면 렌더러 및 성능"), body);
    auto* perfForm = new QFormLayout(perfGroup);
    perfForm->setSpacing(10);

    auto* backendCombo = new QComboBox(perfGroup);
    backendCombo->addItem(trKo("자동 (권장)"), QStringLiteral("auto"));
    backendCombo->addItem(QStringLiteral("GPU"), QStringLiteral("gpu"));
    backendCombo->addItem(QStringLiteral("CPU"), QStringLiteral("cpu"));
    const int beIdx = backendCombo->findData(settings_.renderBackend());
    backendCombo->setCurrentIndex(beIdx >= 0 ? beIdx : 0);
    perfForm->addRow(trKo("화면 렌더러"), backendCombo);

    auto* diagCheck = new QCheckBox(QStringLiteral("상태 표시줄에 렌더링 경로 및 폴백 사유 표시"), perfGroup);
    diagCheck->setChecked(settings_.renderDiagnostics());
    perfForm->addRow(QStringLiteral("렌더링 진단"), diagCheck);

    auto* renderCacheCombo = new QComboBox(perfGroup);
    renderCacheCombo->addItem(QStringLiteral("자동 (기본값)"), 0);
    renderCacheCombo->addItem(QStringLiteral("256 MB"), 256);
    renderCacheCombo->addItem(QStringLiteral("512 MB"), 512);
    renderCacheCombo->addItem(QStringLiteral("1024 MB"), 1024);
    renderCacheCombo->addItem(QStringLiteral("2048 MB"), 2048);
    const int rcIdx = renderCacheCombo->findData(settings_.renderCacheMb());
    renderCacheCombo->setCurrentIndex(rcIdx >= 0 ? rcIdx : 0);
    perfForm->addRow(QStringLiteral("렌더 메모리 캐시"), renderCacheCombo);

    auto* diskCacheCombo = new QComboBox(perfGroup);
    diskCacheCombo->addItem(QStringLiteral("사용 안 함"), 0);
    diskCacheCombo->addItem(QStringLiteral("50 MB"), 50);
    diskCacheCombo->addItem(QStringLiteral("100 MB"), 100);
    diskCacheCombo->addItem(QStringLiteral("250 MB"), 250);
    diskCacheCombo->addItem(QStringLiteral("500 MB"), 500);
    diskCacheCombo->addItem(QStringLiteral("1024 MB (기본값)"), 1024);
    diskCacheCombo->addItem(QStringLiteral("2048 MB"), 2048);
    const int dcIdx = diskCacheCombo->findData(settings_.diskCacheMb());
    diskCacheCombo->setCurrentIndex(dcIdx >= 0 ? dcIdx : 5);
    perfForm->addRow(QStringLiteral("홈 미리보기 캐시"), diskCacheCombo);
    bodyLayout->addWidget(perfGroup);

    // 3. 시작 및 언어
    auto* startupGroup = new QGroupBox(QStringLiteral("시작 및 언어"), body);
    auto* startupForm = new QFormLayout(startupGroup);
    startupForm->setSpacing(10);

    auto* workspaceCombo = new QComboBox(startupGroup);
    workspaceCombo->addItem(QStringLiteral("리더 모드 (문서 열람)"), QStringLiteral("reader"));
    workspaceCombo->addItem(QStringLiteral("편집기 모드 (PDF 편집)"), QStringLiteral("editor"));
    const int wsIdx = workspaceCombo->findData(settings_.startupWorkspace());
    workspaceCombo->setCurrentIndex(wsIdx >= 0 ? wsIdx : 0);
    startupForm->addRow(QStringLiteral("기본 시작 작업 공간"), workspaceCombo);

    auto* langCombo = new QComboBox(startupGroup);
    langCombo->addItem(trKo("한국어"), QStringLiteral("ko"));
    langCombo->addItem(QStringLiteral("English"), QStringLiteral("en"));
    const int langIdx = langCombo->findData(settings_.uiLanguage());
    langCombo->setCurrentIndex(langIdx >= 0 ? langIdx : 0);
    startupForm->addRow(QStringLiteral("언어 (편집기/재시작 후 반영)"), langCombo);
    bodyLayout->addWidget(startupGroup);

    // 4. 업데이트
    auto* updateGroup = new QGroupBox(QStringLiteral("업데이트 및 시스템"), body);
    auto* updateForm = new QFormLayout(updateGroup);
    updateForm->setSpacing(10);
    auto* silentCheck = new QCheckBox(QStringLiteral("업데이트 설치 시 추가 확인 없이 진행"), updateGroup);
    silentCheck->setChecked(settings_.silentInstallEnabled());
    updateForm->addRow(QStringLiteral("자동 업데이트"), silentCheck);
    auto* sidecarCheck = new QCheckBox(
        trKo("원본 PDF를 수정하지 않고 별도 사이드카 파일에 주석 자동 저장"), updateGroup);
    sidecarCheck->setChecked(settings_.annotationSidecarAutosave());
    updateForm->addRow(trKo("주석 보관"), sidecarCheck);
    auto* defaultAppBtn = new QPushButton(QStringLiteral("PDF 기본 앱 / 브라우저 설정..."), updateGroup);
    connect(defaultAppBtn, &QPushButton::clicked, this, &MainWindow::showDefaultAppDialog);
    updateForm->addRow(QStringLiteral("기본 앱"), defaultAppBtn);
    bodyLayout->addWidget(updateGroup);
    updateGroup->setVisible(!embeddedMode_);

    bodyLayout->addStretch(1);
    scroll->setWidget(body);
    outer->addWidget(scroll, 1);

    auto* btnRow = new QHBoxLayout();
    auto* resetBtn = new QPushButton(QStringLiteral("기본값 복원"), &dlg);
    connect(resetBtn, &QPushButton::clicked, &dlg, [&]() {
        themeCombo->setCurrentIndex(0);
        scrollCombo->setCurrentIndex(0);
        sidebarCombo->setCurrentIndex(0);
        badgeCombo->setCurrentIndex(0);
        backendCombo->setCurrentIndex(0);
        diagCheck->setChecked(false);
        renderCacheCombo->setCurrentIndex(0);
        diskCacheCombo->setCurrentIndex(5);
        workspaceCombo->setCurrentIndex(0);
        silentCheck->setChecked(false);
    });

    auto* okBtn = new QPushButton(QStringLiteral("확인"), &dlg);
    okBtn->setProperty("accent", true);
    okBtn->setDefault(true);
    auto* cancelBtn = new QPushButton(trKo("취소"), &dlg);
    connect(okBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);

    btnRow->addWidget(resetBtn);
    btnRow->addStretch(1);
    btnRow->addWidget(cancelBtn);
    btnRow->addWidget(okBtn);
    outer->addLayout(btnRow);

    applyWindowDarkTitleBar(&dlg, darkTheme_);
    if (dlg.exec() != QDialog::Accepted) {
        return;
    }

    if (!smokeMode_) {
        settings_.setRenderDiagnostics(diagCheck->isChecked());
        settings_.setDiskCacheMb(diskCacheCombo->currentData().toInt());
        applySceneDiskCacheSetting();
        settings_.setStartupWorkspace(workspaceCombo->currentData().toString());
        settings_.setUiLanguage(langCombo->currentData().toString());
        settings_.setAnnotationSidecarAutosave(sidecarCheck->isChecked());
        if (!embeddedMode_) settings_.setSilentInstallEnabled(silentCheck->isChecked());
    }
    applyRenderCacheSetting(renderCacheCombo->currentData().toInt());
    if (annotSidecarAct_) {
        annotSidecarAct_->blockSignals(true);
        annotSidecarAct_->setChecked(sidecarCheck->isChecked());
        annotSidecarAct_->blockSignals(false);
    }
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(i))) {
            tab->setAnnotationSidecarMode(sidecarCheck->isChecked());
        }
    }
    applyAppearanceChoice(themeCombo->currentData().toString());
    selectPageScrollMode(scrollCombo->currentData().toString());
    selectSidebarMode(sidebarCombo->currentData().toString(), !smokeMode_);
    selectTabBadgeMode(badgeCombo->currentData().toString());
    selectRenderBackend(backendCombo->currentData().toString());
    if (renderDiagAct_) {
        renderDiagAct_->blockSignals(true);
        renderDiagAct_->setChecked(diagCheck->isChecked());
        renderDiagAct_->blockSignals(false);
    }
    syncToolbar();
    statusBar()->showMessage(QStringLiteral("환경설정을 저장했습니다."), 3000);
}

void MainWindow::printCurrentDocument() {
    ReaderTab* tab = currentTab();
    if (!tab || !tab->canvas()->hasDocument()) {
        statusBar()->showMessage(QStringLiteral("인쇄할 문서가 열려 있지 않습니다."), 3000);
        return;
    }
    const QString pdfPath = tab->canvas()->pdfPath();
    const int pageCount = tab->canvas()->pageCount();
    const int curPage = tab->canvas()->currentPage();
    if (pdfPath.isEmpty() || pageCount <= 0) {
        QMessageBox::warning(this, QStringLiteral("인쇄 오류"), QStringLiteral("인쇄할 PDF 데이터를 찾을 수 없습니다."));
        return;
    }

    const QString docName = QFileInfo(tab->displayPath()).completeBaseName();

    auto initPrinter = [&](QPrinter* pr, const QString& duplexMode) {
        pr->setDocName(docName);
        if (duplexMode == QStringLiteral("long")) {
            pr->setDuplex(QPrinter::DuplexLongSide);
        } else if (duplexMode == QStringLiteral("short")) {
            pr->setDuplex(QPrinter::DuplexShortSide);
        } else {
            pr->setDuplex(QPrinter::DuplexNone);
        }
    };

    QDialog dlg(this);
    dlg.setWindowTitle(trKo("인쇄"));
    dlg.resize(1050, 720);

    auto* layout = new QHBoxLayout(&dlg);
    auto* controls = new QFrame(&dlg);
    controls->setObjectName(QStringLiteral("printSettingsCard"));
    controls->setMinimumWidth(270);
    controls->setMaximumWidth(340);
    auto* side = new QVBoxLayout(controls);
    side->setContentsMargins(18, 18, 18, 18);
    side->setSpacing(12);

    auto* settingsHeader = new QHBoxLayout();
    auto* settingsIcon = new QLabel(controls);
    settingsIcon->setPixmap(fluentIcon(QStringLiteral("print"), QColor(), 20).pixmap(20, 20));
    auto* settingsTitle = new QLabel(trKo("인쇄 설정"), controls);
    settingsTitle->setProperty("role", QStringLiteral("cardTitle"));
    settingsHeader->addWidget(settingsIcon);
    settingsHeader->addWidget(settingsTitle);
    settingsHeader->addStretch(1);
    side->addLayout(settingsHeader);

    auto* desc = new QLabel(trKo("미리보기를 확인하면서 출력 옵션을 선택하세요."), controls);
    desc->setProperty("role", QStringLiteral("secondary"));
    desc->setWordWrap(true);
    side->addWidget(desc);

    auto* form = new QFormLayout();
    form->setVerticalSpacing(10);

    QPrinter previewPrinter(QPrinter::HighResolution);
    initPrinter(&previewPrinter, settings_.printDuplexMode());

    auto* printerCombo = new QComboBox(controls);
    const QList<QPrinterInfo> printers = QPrinterInfo::availablePrinters();
    for (const QPrinterInfo& info : printers) {
        printerCombo->addItem(info.printerName(), info.printerName());
    }
    const QString defaultPrinterName = previewPrinter.printerName();
    const int defIdx = printerCombo->findData(defaultPrinterName);
    if (defIdx >= 0) {
        printerCombo->setCurrentIndex(defIdx);
    } else if (!defaultPrinterName.isEmpty()) {
        printerCombo->insertItem(0, defaultPrinterName, defaultPrinterName);
        printerCombo->setCurrentIndex(0);
    }
    if (printerCombo->count() == 0) {
        printerCombo->addItem(trKo("기본 프린터"), QString());
        printerCombo->setEnabled(false);
    }
    form->addRow(trKo("프린터:"), printerCombo);

    auto* modeCombo = new QComboBox(controls);
    modeCombo->addItem(trKo("전체 페이지"), QStringLiteral("all"));
    modeCombo->addItem(trKo("현재 페이지"), QStringLiteral("current"));
    modeCombo->addItem(trKo("지정한 페이지"), QStringLiteral("range"));
    form->addRow(trKo("인쇄 범위:"), modeCombo);

    auto* rangeBox = new QWidget(controls);
    auto* rangeLayout = new QHBoxLayout(rangeBox);
    rangeLayout->setContentsMargins(0, 0, 0, 0);
    auto* fromSpin = new QSpinBox(rangeBox);
    auto* toSpin = new QSpinBox(rangeBox);
    fromSpin->setRange(1, pageCount);
    toSpin->setRange(1, pageCount);
    fromSpin->setValue(1);
    toSpin->setValue(pageCount);
    rangeLayout->addWidget(fromSpin);
    rangeLayout->addWidget(new QLabel(QStringLiteral("–"), rangeBox));
    rangeLayout->addWidget(toSpin);
    form->addRow(trKo("쪽 지정:"), rangeBox);

    auto* reverseCheck = new QCheckBox(trKo("역순 인쇄"), controls);
    form->addRow(QString(), reverseCheck);

    auto* orientationCombo = new QComboBox(controls);
    orientationCombo->addItem(trKo("자동 (문서 방향)"), QStringLiteral("auto"));
    orientationCombo->addItem(trKo("세로"), QStringLiteral("portrait"));
    orientationCombo->addItem(trKo("가로"), QStringLiteral("landscape"));
    form->addRow(trKo("용지 방향:"), orientationCombo);

    auto* duplexCombo = new QComboBox(controls);
    duplexCombo->addItem(trKo("단면 인쇄"), QStringLiteral("simplex"));
    duplexCombo->addItem(trKo("양면 인쇄 (긴 쪽 넘김)"), QStringLiteral("long"));
    duplexCombo->addItem(trKo("양면 인쇄 (짧은 쪽 넘김)"), QStringLiteral("short"));
    const int duplexIdx = duplexCombo->findData(settings_.printDuplexMode());
    duplexCombo->setCurrentIndex(std::max(0, duplexIdx));
    form->addRow(trKo("인쇄 방식:"), duplexCombo);

    auto* copiesSpin = new QSpinBox(controls);
    copiesSpin->setRange(1, 999);
    copiesSpin->setValue(1);
    form->addRow(trKo("매수:"), copiesSpin);
    side->addLayout(form);
    side->addStretch(1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, controls);
    QPushButton* printBtn = buttons->addButton(trKo("인쇄"), QDialogButtonBox::AcceptRole);
    printBtn->setIcon(fluentIcon(QStringLiteral("print")));
    printBtn->setProperty("accent", true);
    printBtn->setDefault(true);
    if (auto* cancelBtn = buttons->button(QDialogButtonBox::Cancel)) {
        cancelBtn->setText(trKo("취소"));
    }
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    side->addWidget(buttons);

    auto* previewCard = new QFrame(&dlg);
    previewCard->setObjectName(QStringLiteral("printPreviewCard"));
    auto* previewColumn = new QVBoxLayout(previewCard);
    previewColumn->setContentsMargins(14, 14, 14, 14);
    previewColumn->setSpacing(10);

    auto* previewTitle = new QLabel(trKo("인쇄 미리보기"), previewCard);
    previewTitle->setProperty("role", QStringLiteral("cardTitle"));
    previewColumn->addWidget(previewTitle);

    auto* previewModeTabs = new QTabBar(previewCard);
    previewModeTabs->addTab(QStringLiteral("표준"));
    previewModeTabs->addTab(QStringLiteral("오버프린트"));
    previewColumn->addWidget(previewModeTabs);

    auto* previewWidget = new QPrintPreviewWidget(&previewPrinter, previewCard);
    previewWidget->setObjectName(QStringLiteral("printPreviewWidget"));
    previewWidget->setZoomMode(QPrintPreviewWidget::FitInView);
    previewColumn->addWidget(previewWidget, 1);

    layout->addWidget(controls);
    layout->addWidget(previewCard, 1);

    auto selectedPages = [&]() -> QVector<int> {
        QVector<int> pages;
        const QString mode = modeCombo->currentData().toString();
        if (mode == QStringLiteral("current")) {
            pages.append(std::clamp(curPage, 0, pageCount - 1));
        } else if (mode == QStringLiteral("range")) {
            const int start = std::clamp(fromSpin->value() - 1, 0, pageCount - 1);
            const int end = std::clamp(toSpin->value() - 1, start, pageCount - 1);
            for (int p = start; p <= end; ++p) {
                pages.append(p);
            }
        } else {
            for (int p = 0; p < pageCount; ++p) {
                pages.append(p);
            }
        }
        if (reverseCheck->isChecked()) {
            std::reverse(pages.begin(), pages.end());
        }
        return pages;
    };

    auto applyOptionsToPrinter = [&](QPrinter* pr, int copies) {
        const QString pName = printerCombo->currentData().toString();
        if (!pName.isEmpty()) {
            pr->setPrinterName(pName);
        }
        const QString mode = modeCombo->currentData().toString();
        if (mode == QStringLiteral("current")) {
            pr->setPrintRange(QPrinter::CurrentPage);
        } else if (mode == QStringLiteral("range")) {
            pr->setPrintRange(QPrinter::PageRange);
        } else {
            pr->setPrintRange(QPrinter::AllPages);
        }
        pr->setFromTo(fromSpin->value(), toSpin->value());
        pr->setPageOrder(reverseCheck->isChecked() ? QPrinter::LastPageFirst : QPrinter::FirstPageFirst);
        const QString duplex = duplexCombo->currentData().toString();
        if (duplex == QStringLiteral("long")) {
            pr->setDuplex(QPrinter::DuplexLongSide);
        } else if (duplex == QStringLiteral("short")) {
            pr->setDuplex(QPrinter::DuplexShortSide);
        } else {
            pr->setDuplex(QPrinter::DuplexNone);
        }
        pr->setCopyCount(std::max(1, copies));

        const QString orient = orientationCombo->currentData().toString();
        if (orient == QStringLiteral("landscape")) {
            pr->setPageOrientation(QPageLayout::Landscape);
        } else if (orient == QStringLiteral("portrait")) {
            pr->setPageOrientation(QPageLayout::Portrait);
        } else {
            const QVector<int> pages = selectedPages();
            if (!pages.isEmpty()) {
                const QSizeF sz = tab->canvas()->pageSize(pages.first());
                pr->setPageOrientation(
                    sz.width() > sz.height() ? QPageLayout::Landscape : QPageLayout::Portrait);
            }
        }
    };

    auto paintDocument = [&](QPrinter* targetPrinter, bool showProgress, bool overprintPreview) -> bool {
        const QVector<int> pages = selectedPages();
        if (pages.isEmpty()) {
            return false;
        }
        const QString orient = orientationCombo->currentData().toString();

        std::unique_ptr<QProgressDialog> progress;
        if (showProgress) {
            progress = std::make_unique<QProgressDialog>(
                trKo("인쇄용 페이지를 준비하는 중입니다…"),
                trKo("취소"),
                0,
                pages.size(),
                this);
            progress->setWindowTitle(trKo("인쇄"));
            progress->setMinimumDuration(0);
            progress->setWindowModality(Qt::WindowModal);
        }

        QPainter painter;
        if (!painter.begin(targetPrinter)) {
            if (progress) {
                progress->close();
            }
            QMessageBox::warning(
                this,
                trKo("인쇄 실패"),
                trKo("선택한 프린터에서 인쇄를 시작할 수 없습니다."));
            return false;
        }
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

        bool canceled = false;
        const bool doOverprint = overprintPreview && !showProgress;
        for (int i = 0; i < pages.size(); ++i) {
            if (progress) {
                if (progress->wasCanceled()) {
                    canceled = true;
                    break;
                }
                progress->setValue(i);
                progress->setLabelText(
                    QStringLiteral("인쇄 중 (%1 / %2 페이지)...").arg(i + 1).arg(pages.size()));
                QApplication::processEvents();
            }

            const int pageIdx = pages[i];
            const QSizeF ps = tab->canvas()->pageSize(pageIdx);
            const double pw = std::max(1.0, ps.width());
            const double ph = std::max(1.0, ps.height());

            if (i > 0) {
                if (orient == QStringLiteral("auto")) {
                    targetPrinter->setPageOrientation(
                        pw > ph ? QPageLayout::Landscape : QPageLayout::Portrait);
                }
                if (!targetPrinter->newPage()) {
                    canceled = true;
                    break;
                }
            }

            const QRectF printable(targetPrinter->pageRect(QPrinter::DevicePixel));
            const QRectF vp(painter.viewport());
            const QRectF targetArea = (vp.width() > 0.0 && vp.height() > 0.0)
                                          ? vp
                                          : QRectF(0.0, 0.0, printable.width(), printable.height());
            const double renderZoom = std::min({
                300.0 / 72.0,
                targetArea.width() / pw,
                targetArea.height() / ph,
            });
            QImage img;
            if (doOverprint) {
                const double ovZoom = std::min({renderZoom, 1.5, 1400.0 / std::max(pw, ph)});
                img = PdfBridge::instance().renderOverprintBgra(
                    pdfPath, pageIdx, static_cast<float>(std::max(0.2, ovZoom)), 1400);
            } else {
                img = PdfBridge::instance().renderBgra(
                    pdfPath,
                    pageIdx,
                    static_cast<float>(std::max(0.2, renderZoom)),
                    showProgress ? 4096 : 1600);
            }
            if (!img.isNull()) {
                const QSizeF scaledSz = QSizeF(img.size()).scaled(targetArea.size(), Qt::KeepAspectRatio);
                const QRectF destRect(
                    targetArea.left() + (targetArea.width() - scaledSz.width()) * 0.5,
                    targetArea.top() + (targetArea.height() - scaledSz.height()) * 0.5,
                    scaledSz.width(),
                    scaledSz.height());
                painter.drawImage(destRect, img);
            }
        }

        if (canceled) {
            painter.end();
            targetPrinter->abort();
            return false;
        }
        if (progress) {
            progress->setValue(pages.size());
        }
        painter.end();
        return true;
    };

    connect(previewWidget, &QPrintPreviewWidget::paintRequested, &dlg, [&](QPrinter* pr) {
        paintDocument(pr, false, previewModeTabs->currentIndex() == 1);
    });

    auto updateRangeState = [&]() {
        rangeBox->setEnabled(modeCombo->currentData().toString() == QStringLiteral("range"));
    };
    connect(modeCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dlg, [&](int) {
        updateRangeState();
    });
    connect(fromSpin, qOverload<int>(&QSpinBox::valueChanged), &dlg, [&](int val) {
        toSpin->setMinimum(val);
    });

    QTimer previewTimer(&dlg);
    previewTimer.setSingleShot(true);
    previewTimer.setInterval(80);
    connect(&previewTimer, &QTimer::timeout, &dlg, [&]() {
        applyOptionsToPrinter(&previewPrinter, 1);
        previewWidget->updatePreview();
    });
    auto schedulePreview = [&]() { previewTimer.start(); };

    connect(printerCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dlg, schedulePreview);
    connect(modeCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dlg, schedulePreview);
    connect(fromSpin, qOverload<int>(&QSpinBox::valueChanged), &dlg, schedulePreview);
    connect(toSpin, qOverload<int>(&QSpinBox::valueChanged), &dlg, schedulePreview);
    connect(reverseCheck, &QCheckBox::toggled, &dlg, schedulePreview);
    connect(orientationCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dlg, schedulePreview);
    connect(duplexCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dlg, schedulePreview);
    connect(previewModeTabs, &QTabBar::currentChanged, &dlg, schedulePreview);
    connect(copiesSpin, qOverload<int>(&QSpinBox::valueChanged), &dlg, schedulePreview);

    updateRangeState();
    previewTimer.start(0);

    applyWindowDarkTitleBar(&dlg, darkTheme_);
    if (dlg.exec() != QDialog::Accepted) {
        return;
    }

    const QString chosenDuplex = duplexCombo->currentData().toString();
    if (!smokeMode_) {
        settings_.setPrintDuplexMode(chosenDuplex);
    }

    QPrinter finalPrinter(QPrinter::HighResolution);
    initPrinter(&finalPrinter, chosenDuplex);
    applyOptionsToPrinter(&finalPrinter, copiesSpin->value());
    if (paintDocument(&finalPrinter, true, false)) {
        statusBar()->showMessage(
            QStringLiteral("인쇄 작업을 전송했습니다 (%1페이지).").arg(selectedPages().size()), 4000);
    } else {
        statusBar()->showMessage(QStringLiteral("인쇄가 취소되었습니다."), 3000);
    }
}

void MainWindow::openEditor(const QString& pdfPath) {
    if (isEditorBlocked()) return;
    QString path = pdfPath;
    if (auto* active = currentTab(); path.isEmpty() && active && !active->displayPath().isEmpty()) {
        path = active->displayPath();
    }
    if (path.endsWith(QStringLiteral(".hwpx"), Qt::CaseInsensitive)) {
        if (showHwpxEditorDialog(this, path, darkTheme_)) {
            for (int i = 0; i < tabs_->count(); ++i) {
                auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(i));
                if (tab && QFileInfo(tab->displayPath()) == QFileInfo(path)) {
                    tab->reloadFromDiskPreservingView();
                }
            }
            statusBar()->showMessage(QStringLiteral("HWPX 문서를 저장하고 다시 불러왔습니다."), 4000);
        }
        return;
    }
    if (path.endsWith(QStringLiteral(".hwp"), Qt::CaseInsensitive)) {
        QMessageBox::information(this, QStringLiteral("Leaflet"),
                                 QStringLiteral("구형 바이너리 .hwp 파일은 읽기 전용입니다. .hwpx 파일만 직접 편집할 수 있습니다."));
        return;
    }
    if (!path.endsWith(".pdf", Qt::CaseInsensitive))
        path = QFileDialog::getOpenFileName(this, "PDF 편집", {}, "PDF (*.pdf)");
    if (path.isEmpty()) return;

    const QString canonical = QFileInfo(path).canonicalFilePath();
    const QString matchKey = canonical.isEmpty() ? QFileInfo(path).absoluteFilePath() : canonical;

    // Prompt before handing off a PDF that has unsaved reader annotations.
    for (int i = 0; i < tabs_->count(); ++i) {
        auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(i));
        if (!tab || !tab->hasUnsavedAnnotations()) continue;
        const QString tCanon = QFileInfo(tab->displayPath()).canonicalFilePath();
        const QString tKey = tCanon.isEmpty() ? QFileInfo(tab->displayPath()).absoluteFilePath() : tCanon;
        if (QString::compare(tKey, matchKey, Qt::CaseInsensitive) != 0) continue;
        QMessageBox box(this);
        box.setIcon(QMessageBox::Question);
        box.setWindowTitle(trKo("저장하지 않은 주석"));
        box.setText(trKo("편집기를 열기 전에 리더의 주석 변경 사항을 어떻게 처리할까요?"));
        QPushButton* saveBtn = box.addButton(trKo("저장 후 편집기 열기"), QMessageBox::AcceptRole);
        QPushButton* discardBtn = box.addButton(trKo("주석 버리고 열기"), QMessageBox::DestructiveRole);
        box.addButton(trKo("취소"), QMessageBox::RejectRole);
        box.exec();
        if (box.clickedButton() == saveBtn) {
            if (!tab->saveReaderAnnotations()) return;
        } else if (box.clickedButton() == discardBtn) {
            tab->discardReaderAnnotations();
        } else {
            return;
        }
        break;
    }

    for (int i = editorWindows_.size() - 1; i >= 0; --i) {
        EditorWindow* existing = editorWindows_.at(i).data();
        if (!existing) {
            editorWindows_.removeAt(i);
            continue;
        }
        const QString exCanon = QFileInfo(existing->sourcePath()).canonicalFilePath();
        const QString exKey = exCanon.isEmpty() ? QFileInfo(existing->sourcePath()).absoluteFilePath() : exCanon;
        if (QString::compare(exKey, matchKey, Qt::CaseInsensitive) == 0) {
            existing->showNormal();
            existing->raise();
            existing->activateWindow();
            return;
        }
    }

    ReaderTab* active = currentTab();
    EditorLaunchOptions opts;
    opts.pdfPath = path;
    opts.sceneService = sceneService_;
    opts.sidebarWidth = settings_.thumbnailWidth();
    opts.cpuDefault = cpuDefault_;
    opts.darkTheme = darkTheme_;
    opts.docNight = settings_.documentNight();
    if (active && QFileInfo(active->renderPdfPath()) == QFileInfo(path)) {
        opts.initialView = active->captureViewState();
    }
    QPointer<MainWindow> self(this);
    opts.onSavedInPlace = [self, matchKey]() {
        if (!self) return;
        for (int i = 0; i < self->tabs_->count(); ++i) {
            auto* tab = qobject_cast<ReaderTab*>(self->tabs_->widget(i));
            if (!tab) continue;
            const QString tCanon = QFileInfo(tab->renderPdfPath()).canonicalFilePath();
            const QString tKey = tCanon.isEmpty() ? QFileInfo(tab->renderPdfPath()).absoluteFilePath() : tCanon;
            if (QString::compare(tKey, matchKey, Qt::CaseInsensitive) == 0) {
                tab->reloadFromDiskPreservingView();
            }
        }
    };

    auto* editor = new EditorWindow(std::move(opts), nullptr);
    const QSize targetSize = isMaximized() ? QSize(1280, 840) : size().expandedTo(QSize(1180, 780));
    editor->resize(targetSize);
    editorWindows_.append(editor);
    editor->show();
    editor->raise();
    editor->activateWindow();
}

void MainWindow::showHelpDialog() {
    const bool korean = (resolveEffectiveUpdateLanguage(settings_) == QLatin1String("ko"));
    QDialog dlg(this);
    dlg.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    dlg.setWindowTitle(korean ? QStringLiteral("Leaflet 사용법") : QStringLiteral("Leaflet User Guide"));
    dlg.resize(680, 620);
    auto* layout = new QVBoxLayout(&dlg);
    auto* browser = new QTextBrowser(&dlg);
    browser->setOpenExternalLinks(true);
    if (korean) {
        browser->setHtml(QStringLiteral(
            "<h2>Leaflet v%1 사용법</h2>"
            "<p style='color:#666'>가벼운 PDF·AI·EPS·HWP/HWPX 보기 · 양식 입력 · 서명 · 주석 · OCR · 편집 도구</p>"
            "<h3>파일 · 탭 · 업데이트</h3>"
            "<ul>"
            "<li><b>Ctrl+O / Ctrl+T / Ctrl+W</b>: 열기(다중 선택) / 새 탭 / 탭 닫기</li>"
            "<li><b>Ctrl+Shift+T / Ctrl+Shift+N</b>: 닫은 탭 다시 열기 / 새 창 (탭 드래그로 분리)</li>"
            "<li><b>Ctrl+S</b>: 리더의 미저장 주석 또는 편집기 변경 사항을 안전하게 저장</li>"
            "<li><b>Ctrl+P</b>: 통합 인쇄 미리보기 (프린터·범위·방향·역순·매수·양면·오버프린트 확인)</li>"
            "<li><b>Ctrl+E</b>: PDF 편집 창 열기 / HWPX 본문·표 셀·메모 직접 편집</li>"
            "<li>GitHub판은 24시간마다 업데이트를 확인하며(종량제·테더링 제외), SHA-256 검증 후 설치합니다.</li>"
            "</ul>"
            "<h3>보기 · 이동 · 검색</h3>"
            "<ul>"
            "<li><b>Ctrl+= / Ctrl+- / Ctrl+휠</b>: 확대·축소 &nbsp;|&nbsp; <b>Alt+= / Alt+- / Alt+휠</b>: 1%% 미세 조절</li>"
            "<li><b>Ctrl+0 / Ctrl+9 / Ctrl+1</b>: 폭 맞춤 / 쪽 맞춤 / 100%% (최대 3200%%)</li>"
            "<li><b>Ctrl+Shift+2</b>: 두 장 보기 &nbsp;|&nbsp; <b>Ctrl+[ / Ctrl+]</b>: 보기 회전</li>"
            "<li><b>Ctrl+G</b>: 페이지 이동 &nbsp;|&nbsp; <b>Alt+← / Alt+→</b> (마우스 뒤로/앞으로): 보기 기록</li>"
            "<li><b>Ctrl+F / F3 / Shift+F3</b>: 문서 찾기 &nbsp;|&nbsp; <b>Ctrl+Shift+C</b>: 읽기 순서 복사</li>"
            "<li><b>Ctrl+Shift+B</b>: 왼쪽 패널 전환 &nbsp;|&nbsp; <b>F5 / F11</b>: 프레젠테이션 / 전체화면</li>"
            "</ul>"
            "<h3>양식(AcroForm) · 서명/도장 · 주석</h3>"
            "<ul>"
            "<li><b>양식 입력</b>: 입력 가능한 PDF 양식 필드를 클릭해 바로 입력(한글·여러 줄·체크박스·라디오·드롭다운·목록)하고 저장</li>"
            "<li><b>Ctrl+Shift+S</b>: 서명/도장 삽입 (펜 그리기, 이미지 배경 자동 투명화, 보관함, 실시간 미리보기 배치)</li>"
            "<li><b>Ctrl+H / Ctrl+M / Ctrl+Shift+M</b>: 하이라이트 / 메모 추가 / 주석 관리</li>"
            "<li><b>Ctrl+Z / Ctrl+Y</b>: 리더 주석 및 편집기 작업 실행 취소 / 다시 실행 (저장 전 원본 미변경)</li>"
            "</ul>"
            "<h3>편집기 · 개체 배치 · OCR</h3>"
            "<ul>"
            "<li><b>인라인 텍스트 수정/추가</b>: 글자 위 클릭 시 페이지 위에서 바로 입력(글꼴·TTF/OTF·크기·색상·스캔 배경 정리)</li>"
            "<li><b>개체 배치</b>: 사각형·이미지 추가 및 기존 PDF 이미지 선택·이동·크기 조절·삭제, <b>자석 정렬</b> 안내선(Ctrl: 안내선만, Shift: 축 고정)</li>"
            "<li><b>Ctrl+Shift+P</b>: 페이지 구성기 &nbsp;|&nbsp; <b>Ctrl+Shift+R</b>: 문서 OCR (장별 미리보기·밝기/대비 보정)</li>"
            "<li>상태 표시줄에 실시간 전원 상태(전원·배터리 / 성능·절전)와 절전 원인을 표시합니다.</li>"
            "</ul>"
        ).arg(QStringLiteral(LEAFLET_APP_VERSION)));
    } else {
        browser->setHtml(QStringLiteral(
            "<h2>Leaflet v%1 User Guide</h2>"
            "<p style='color:#666'>Lightweight PDF, AI, EPS, HWP/HWPX reader, forms, signatures, annotations, OCR, and editor</p>"
            "<h3>Files, Tabs, and Updates</h3>"
            "<ul>"
            "<li><b>Ctrl+O / Ctrl+T / Ctrl+W</b>: Open (multi-select) / New tab / Close tab</li>"
            "<li><b>Ctrl+Shift+T / Ctrl+Shift+N</b>: Reopen closed tab / New window (drag tab to detach)</li>"
            "<li><b>Ctrl+S</b>: Safely save unsaved reader annotations or editor changes</li>"
            "<li><b>Ctrl+P</b>: Integrated print preview with range, duplex, orientation, and overprint check</li>"
            "<li><b>Ctrl+E</b>: Open PDF Editor / edit HWPX body, table-cell text, and memos</li>"
            "<li>GitHub builds verify updates with SHA-256 and skip auto-checks on metered connections.</li>"
            "</ul>"
            "<h3>View, Navigation, and Search</h3>"
            "<ul>"
            "<li><b>Ctrl+= / Ctrl+- / Ctrl+Wheel</b>: Zoom &nbsp;|&nbsp; <b>Alt+= / Alt+- / Alt+Wheel</b>: 1%% step</li>"
            "<li><b>Ctrl+0 / Ctrl+9 / Ctrl+1</b>: Fit width / Fit page / 100%% (up to 3200%%)</li>"
            "<li><b>Ctrl+Shift+2</b>: Two-page view &nbsp;|&nbsp; <b>Ctrl+[ / Ctrl+]</b>: Rotate view</li>"
            "<li><b>Ctrl+G</b>: Go to page &nbsp;|&nbsp; <b>Alt+Left / Alt+Right</b>: History navigation</li>"
            "<li><b>Ctrl+F / F3 / Shift+F3</b>: Find &nbsp;|&nbsp; <b>Ctrl+Shift+C</b>: Copy in reading order</li>"
            "<li><b>Ctrl+Shift+B</b>: Cycle sidebar &nbsp;|&nbsp; <b>F5 / F11</b>: Presentation / Full screen</li>"
            "</ul>"
            "<h3>Forms (AcroForm), Signatures, and Annotations</h3>"
            "<ul>"
            "<li>Click form fields directly to fill Korean/multiline text, checkboxes, radios, combo and list boxes.</li>"
            "<li><b>Ctrl+Shift+S</b>: Insert signature/stamp (pen pad, white-bg removal, saved library, live preview)</li>"
            "<li><b>Ctrl+H / Ctrl+M / Ctrl+Shift+M</b>: Highlight / Add note / Annotation Manager</li>"
            "<li><b>Ctrl+Z / Ctrl+Y</b>: Undo / Redo reader annotations (non-destructive until saved)</li>"
            "</ul>"
            "<h3>Editor, Object Arrange, and OCR</h3>"
            "<ul>"
            "<li><b>Inline text edit/add</b>: Edit directly on the page with font/TTF/size/color/scan cleanup controls</li>"
            "<li><b>Arrange objects</b>: Add rectangles/images, move/resize/delete existing PDF images with magnetic alignment guides</li>"
            "<li><b>Ctrl+Shift+P</b>: Page Organizer &nbsp;|&nbsp; <b>Ctrl+Shift+R</b>: Document OCR Studio</li>"
            "</ul>"
        ).arg(QStringLiteral(LEAFLET_APP_VERSION)));
    }
    layout->addWidget(browser, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dlg);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::accept);
    layout->addWidget(buttons);
    applyWindowDarkTitleBar(&dlg, darkTheme_);
    dlg.exec();
}

void MainWindow::showLicensesDialog() {
    QDialog dlg(this);
    dlg.setWindowTitle(trKo("오픈소스 라이선스"));
    dlg.resize(740, 560);
    auto* layout = new QVBoxLayout(&dlg);
    auto* tabs = new QTabWidget(&dlg);
    const QString sourceUrl = QStringLiteral("https://github.com/loselessss/Leaflet/releases/tag/v%1")
                                  .arg(QStringLiteral(LEAFLET_APP_VERSION));
    auto addTextTab = [tabs](const QString& title, const QString& content, bool html = false) {
        auto* view = new QTextBrowser(tabs);
        view->setOpenExternalLinks(true);
        if (html) {
            view->setHtml(content);
        } else {
            view->setPlainText(content.isEmpty() ? QStringLiteral("(라이선스 파일을 찾을 수 없습니다.)") : content);
        }
        tabs->addTab(view, title);
    };
    const QString summaryHtml = QStringLiteral(
        "<h3>Leaflet v%1</h3>"
        "<p>Copyright (c) 2026 loselessss and contributors · MIT License</p>"
        "<p>이 소프트웨어는 PDF 문서 처리 및 렌더링을 위해 오픈소스 라이브러리를 사용합니다. "
        "해당 버전의 소스 코드 및 의존성 안내는 아래에서 확인할 수 있습니다.</p>"
        "<p><a href='%2'>%2</a></p>"
    ).arg(QStringLiteral(LEAFLET_APP_VERSION), sourceUrl);
    addTextTab(QStringLiteral("요약"), summaryHtml, true);
    addTextTab(QStringLiteral("MIT (Leaflet)"), readTextAsset(QStringLiteral("LICENSE")));
    addTextTab(QStringLiteral("라이선스 목록"), readTextAsset(QStringLiteral("LICENSES.md")));
    addTextTab(QStringLiteral("AGPL-3.0"), readTextAsset(QStringLiteral("licenses/AGPL-3.0.txt")));
    addTextTab(QStringLiteral("GPL-3.0"), readTextAsset(QStringLiteral("licenses/GPL-3.0.txt")));
    addTextTab(QStringLiteral("LGPL-3.0"), readTextAsset(QStringLiteral("licenses/LGPL-3.0.txt")));
    addTextTab(QStringLiteral("Apache-2.0"), readTextAsset(QStringLiteral("licenses/Apache-2.0.txt")));
    addTextTab(QStringLiteral("소스 안내"), readTextAsset(QStringLiteral("SOURCE_CODE.md")));
    layout->addWidget(tabs, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dlg);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::accept);
    layout->addWidget(buttons);
    applyWindowDarkTitleBar(&dlg, darkTheme_);
    dlg.exec();
}

void MainWindow::showDefaultAppDialog() {
    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("PDF 기본 앱 / 브라우저 설정"));
    dlg.resize(480, 290);
    auto* layout = new QVBoxLayout(&dlg);
    auto* desc = new QLabel(
        QStringLiteral("Windows 기본 앱에서 PDF 연결 프로그램을 선택하거나, 브라우저에서 PDF를 외부 앱(Leaflet)으로 열도록 사용자별 정책(HKCU)을 전환합니다."),
        &dlg);
    desc->setWordWrap(true);
    layout->addWidget(desc);

    auto* winBtn = new QPushButton(trKo("Windows 기본 앱 설정 열기"), &dlg);
    winBtn->setProperty("accent", true);
    connect(winBtn, &QPushButton::clicked, &dlg, []() {
        QDesktopServices::openUrl(QUrl(QStringLiteral("ms-settings:defaultapps")));
    });
    layout->addWidget(winBtn);

    auto* edgeCheck = new QCheckBox(QStringLiteral("Microsoft Edge에서 PDF를 항상 외부 앱으로 열기"), &dlg);
    auto* chromeCheck = new QCheckBox(QStringLiteral("Google Chrome에서 PDF를 항상 외부 앱으로 열기"), &dlg);
    auto* firefoxCheck = new QCheckBox(QStringLiteral("Mozilla Firefox에서 내장 PDF 뷰어 끄기"), &dlg);
    QSettings edgeReg(QStringLiteral("HKEY_CURRENT_USER\\Software\\Policies\\Microsoft\\Edge"), QSettings::NativeFormat);
    QSettings chromeReg(QStringLiteral("HKEY_CURRENT_USER\\Software\\Policies\\Google\\Chrome"), QSettings::NativeFormat);
    QSettings firefoxReg(QStringLiteral("HKEY_CURRENT_USER\\Software\\Policies\\Mozilla\\Firefox"), QSettings::NativeFormat);
    edgeCheck->setChecked(edgeReg.value(QStringLiteral("AlwaysOpenPdfExternally"), 0).toInt() == 1);
    chromeCheck->setChecked(chromeReg.value(QStringLiteral("AlwaysOpenPdfExternally"), 0).toInt() == 1);
    firefoxCheck->setChecked(firefoxReg.value(QStringLiteral("DisableBuiltinPDFViewer"), 0).toInt() == 1);
    layout->addSpacing(8);
    layout->addWidget(edgeCheck);
    layout->addWidget(chromeCheck);
    layout->addWidget(firefoxCheck);
    auto* note = new QLabel(QStringLiteral("※ 브라우저 정책 변경은 브라우저를 다시 시작하면 반영됩니다."), &dlg);
    note->setObjectName(QStringLiteral("subtitle"));
    layout->addWidget(note);
    layout->addStretch(1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    layout->addWidget(buttons);
    applyWindowDarkTitleBar(&dlg, darkTheme_);
    if (dlg.exec() == QDialog::Accepted) {
        if (edgeCheck->isChecked()) {
            edgeReg.setValue(QStringLiteral("AlwaysOpenPdfExternally"), 1);
        } else {
            edgeReg.remove(QStringLiteral("AlwaysOpenPdfExternally"));
        }
        if (chromeCheck->isChecked()) {
            chromeReg.setValue(QStringLiteral("AlwaysOpenPdfExternally"), 1);
        } else {
            chromeReg.remove(QStringLiteral("AlwaysOpenPdfExternally"));
        }
        if (firefoxCheck->isChecked()) {
            firefoxReg.setValue(QStringLiteral("DisableBuiltinPDFViewer"), 1);
        } else {
            firefoxReg.remove(QStringLiteral("DisableBuiltinPDFViewer"));
        }
        edgeReg.sync();
        chromeReg.sync();
        firefoxReg.sync();
        statusBar()->showMessage(QStringLiteral("브라우저 PDF 설정을 저장했습니다."), 3000);
    }
}

void MainWindow::applySceneDiskCacheSetting() {
    if (!sceneService_) return;
    if (smokeMode_ || embeddedMode_ || !qEnvironmentVariableIsEmpty("LEAFLET_QA_VERSION")) {
        sceneService_->setDiskCache(QString(), 0);
        return;
    }
    const qint64 bytes = static_cast<qint64>(settings_.diskCacheMb()) * 1024LL * 1024LL;
    sceneService_->setDiskCache(settings_.sceneCacheDbPath(), bytes);
}

void MainWindow::scheduleSessionSave() {
    if (smokeMode_ || embeddedMode_) return;
    sessionSaveTimer_.start();
}

SessionState MainWindow::captureSessionState() const {
    SessionState state;
    const QRect g = isMaximized() ? normalGeometry() : geometry();
    if (g.width() >= 400 && g.height() >= 300) {
        state.x = g.x();
        state.y = g.y();
        state.width = g.width();
        state.height = g.height();
        state.hasGeometry = true;
    }
    state.maximized = isMaximized();
    state.activeIndex = tabs_ ? tabs_->currentIndex() : -1;
    if (tabs_) {
        for (int i = 0; i < tabs_->count(); ++i) {
            if (auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(i))) {
                SessionTabState ts;
                ts.path = tab->displayPath();
                ts.sidebarMode = tab->sidebarMode();
                ts.view = tab->captureViewState();
                state.tabs.append(ts);
            }
        }
    }
    return state;
}

void MainWindow::persistSessionAndPositions() {
    if (smokeMode_ || embeddedMode_) return;
    const SessionState state = captureSessionState();
    settings_.saveSession(state);
    for (const SessionTabState& ts : state.tabs) {
        if (!ts.path.isEmpty() && ts.view.valid) {
            settings_.saveReadingPosition(ts.path, ts.view);
        }
    }
}

void MainWindow::startSingleInstanceServer(const QString& serverName) {
    if (singleInstanceServer_ || serverName.isEmpty()) return;
    QLocalServer::removeServer(serverName);
    singleInstanceServer_ = new QLocalServer(this);
    if (!singleInstanceServer_->listen(serverName)) {
        delete singleInstanceServer_;
        singleInstanceServer_ = nullptr;
        return;
    }
    connect(singleInstanceServer_, &QLocalServer::newConnection, this, [this]() {
        while (QLocalSocket* client = singleInstanceServer_->nextPendingConnection()) {
            connect(client, &QLocalSocket::readyRead, this, [this, client]() {
                const QByteArray raw = client->readAll();
                for (const QByteArray& line : raw.split('\n')) {
                    if (line.trimmed().isEmpty()) continue;
                    const QJsonDocument doc = QJsonDocument::fromJson(line);
                    if (!doc.isObject()) continue;
                    const QJsonArray paths = doc.object().value(QStringLiteral("paths")).toArray();
                    for (const QJsonValue& val : paths) {
                        const QString p = val.toString();
                        if (!p.isEmpty() && isSupportedDocument(p) && QFileInfo::exists(p)) {
                            openDocument(p);
                        }
                    }
                    if (isMinimized()) showNormal();
                    raise();
                    activateWindow();
                }
            });
            connect(client, &QLocalSocket::disconnected, client, &QObject::deleteLater);
        }
    });
}

void MainWindow::restoreStartupSession(const QString& initialPdf, bool restoreSessionTabs) {
    if (smokeMode_ || embeddedMode_) {
        if (!initialPdf.isEmpty()) openDocument(initialPdf);
        return;
    }
    SessionState state = settings_.takeUpdateSession();
    const bool fromUpdate = !state.tabs.isEmpty() || state.hasGeometry;
    if (!fromUpdate) {
        state = settings_.loadSession();
    }
    if (state.hasGeometry) {
        QRect rect(state.x, state.y, state.width, state.height);
        bool onScreen = false;
        for (QScreen* s : QGuiApplication::screens()) {
            if (s && s->availableGeometry().intersects(rect)) {
                onScreen = true;
                break;
            }
        }
        if (onScreen) {
            setGeometry(rect);
        } else {
            resize(std::min(state.width, 1400), std::min(state.height, 900));
        }
    }
    if (state.maximized) {
        setWindowState(windowState() | Qt::WindowMaximized);
    }

    if (restoreSessionTabs || fromUpdate) {
        int restoredActive = -1;
        for (int i = 0; i < state.tabs.size(); ++i) {
            const SessionTabState& ts = state.tabs[i];
            if (ts.path.isEmpty() || !QFileInfo::exists(ts.path) || !isSupportedDocument(ts.path)) {
                continue;
            }
            if (openDocument(ts.path, ts.view.valid ? &ts.view : nullptr)) {
                if (auto* tab = currentTab(); tab && !ts.sidebarMode.isEmpty()) {
                    tab->setSidebarMode(ts.sidebarMode);
                }
                if (i == state.activeIndex) {
                    restoredActive = tabs_->currentIndex();
                }
            }
        }
        if (restoredActive >= 0 && restoredActive < tabs_->count()) {
            tabs_->setCurrentIndex(restoredActive);
            showTabs();
        }
    }

    if (!initialPdf.isEmpty() && QFileInfo::exists(initialPdf)) {
        openDocument(initialPdf);
    }
}

bool leafletIsMeteredConnection() {
    const QByteArray overrideVal = qgetenv("LEAFLET_METERED_CONNECTION");
    if (overrideVal == "1") return true;
    if (overrideVal == "0") return false;
    static const bool backendLoaded =
        QNetworkInformation::loadBackendByFeatures(QNetworkInformation::Feature::Metered) ||
        QNetworkInformation::loadDefaultBackend();
    if (backendLoaded) {
        if (const auto* info = QNetworkInformation::instance()) {
            if (info->supports(QNetworkInformation::Feature::Metered)) {
                return info->isMetered();
            }
        }
    }
    return false;
}

void MainWindow::scheduleAutoUpdateCheck() {
    if (smokeMode_ || embeddedMode_ || isMsixPackagedShell()) return;
    cleanStagedInstallerDownloads(QStringLiteral(LEAFLET_APP_VERSION));
    if (leafletIsMeteredConnection()) return;
    bool retryPending = false;
    QFile retryMarker(updateRetryMarkerPath());
    if (retryMarker.open(QIODevice::ReadOnly)) {
        const QString recorded = QString::fromLatin1(retryMarker.readAll()).trimmed();
        retryMarker.close();
        if (recorded == QStringLiteral(LEAFLET_APP_VERSION)) {
            retryPending = true;
        } else {
            QFile::remove(updateRetryMarkerPath());
        }
    }
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    if (!retryPending && (now - settings_.lastUpdateCheckEpoch() < 86400)) return;
    QTimer::singleShot(4000, this, [this]() { checkForUpdates(true); });
}

void MainWindow::checkForUpdates(bool silent) {
    if (smokeMode_ || embeddedMode_ || isMsixPackagedShell() || updateCheckInFlight_) return;
    if (silent && leafletIsMeteredConnection()) return;
    if (!network_) {
        network_ = new QNetworkAccessManager(this);
    }
    if (!backgroundUpdater_) {
        backgroundUpdater_ = new BackgroundUpdater(this);
    }
    updateCheckInFlight_ = true;
    settings_.setLastUpdateCheckEpoch(QDateTime::currentSecsSinceEpoch());
    QNetworkRequest req(QUrl(QStringLiteral("https://api.github.com/repos/loselessss/Leaflet/releases/latest")));
    req.setRawHeader("User-Agent", QByteArray("Leaflet/") + QByteArrayLiteral(LEAFLET_APP_VERSION));
    req.setRawHeader("Accept", "application/vnd.github+json");
    req.setRawHeader("X-GitHub-Api-Version", "2022-11-28");
    QNetworkReply* reply = network_->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, silent]() {
        updateCheckInFlight_ = false;
        const auto netErr = reply->error();
        const QString netErrStr = reply->errorString();
        const QByteArray payload = reply->readAll();
        reply->deleteLater();
        if (netErr != QNetworkReply::NoError) {
            if (!silent) {
                QMessageBox::warning(
                    this,
                    trKo("업데이트 확인 실패"),
                    QStringLiteral("최신 버전 정보를 확인할 수 없습니다.\n%1").arg(netErrStr));
            }
            return;
        }
        const QString lang = resolveEffectiveUpdateLanguage(settings_);
        AvailableUpdate update;
        QString parseErr;
        if (!parseGitHubReleaseJson(payload, QStringLiteral(LEAFLET_APP_VERSION), lang, &update, &parseErr)) {
            if (!parseErr.isEmpty()) {
                if (!silent) {
                    QMessageBox::warning(this, trKo("업데이트 확인 실패"), parseErr);
                }
            } else if (!silent) {
                QMessageBox::information(
                    this,
                    trKo("업데이트 확인"),
                    QStringLiteral("현재 최신 버전(v%1)을 사용 중입니다.").arg(QStringLiteral(LEAFLET_APP_VERSION)));
            }
            return;
        }
        if (!silent) {
            presentUpdateDialog(update);
            return;
        }
        if (leafletIsMeteredConnection()) return;
        const QString scope = settings_.silentInstallEnabled()
                                  ? detectInstallationScope(isMsixPackagedShell())
                                  : QString();
        if (!scope.isEmpty() && update.hasAsset && !update.asset.sha256.isEmpty()) {
            if (backgroundUpdater_->start(
                    network_, update, QStringLiteral(LEAFLET_APP_VERSION), lang, scope)) {
                return;
            }
        }
        const auto answer = QMessageBox::question(
            this,
            trKo("Leaflet 업데이트"),
            QStringLiteral("Leaflet %1 업데이트가 있습니다.\n자세히 볼까요?").arg(update.version));
        if (answer == QMessageBox::Yes) {
            presentUpdateDialog(update);
        }
    });
}

void MainWindow::presentUpdateDialog(const AvailableUpdate& update) {
    if (!network_) {
        network_ = new QNetworkAccessManager(this);
    }
    const QString lang = resolveEffectiveUpdateLanguage(settings_);
    QString downloadedPath;
    if (!showNativeUpdateDialog(
            this,
            network_,
            update,
            QStringLiteral(LEAFLET_APP_VERSION),
            lang,
            darkTheme_,
            leafletIsMeteredConnection(),
            &downloadedPath)) {
        return;
    }
    if (downloadedPath.isEmpty()) return;
    const auto answer = QMessageBox::question(
        this,
        QStringLiteral("Leaflet"),
        QStringLiteral("업데이트를 설치하고 Leaflet을 종료할까요?\n열려 있는 탭은 다음 실행 시 복원됩니다."));
    if (answer != QMessageBox::Yes) return;

    settings_.writeUpdateSession(captureSessionState());
    QString launchErr;
    if (!launchInteractiveInstaller(downloadedPath, lang, &launchErr)) {
        settings_.takeUpdateSession();
        QMessageBox::warning(this, QStringLiteral("Leaflet"), launchErr);
        return;
    }
    updateHandoffInProgress_ = true;
    close();
}

void MainWindow::detachTabToNewWindow(int index) {
    if (index < 0 || index >= tabs_->count()) return;
    auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(index));
    if (!tab || tab->displayPath().isEmpty()) return;
    const QString path = tab->displayPath();
    settings_.saveReadingPosition(path, tab->captureViewState());
    QStringList args{QStringLiteral("--new-window"), path};
    if (embeddedMode_) args.append(QStringLiteral("--embedded"));
    if (QCoreApplication::arguments().contains(QStringLiteral("--read-only"))) {
        args.append(QStringLiteral("--read-only"));
    }
    if (QProcess::startDetached(QCoreApplication::applicationFilePath(), args)) {
        onCloseTab(index);
    }
}

void MainWindow::updateRenderDiagnostics(ReaderTab* tab, bool onDoc, bool hasDoc) {
    if (!renderDiagLabel_) return;
    const bool showDiag = onDoc && settings_.renderDiagnostics();
    renderDiagLabel_->setVisible(showDiag);
    if (!showDiag || !tab) {
        renderDiagLabel_->clear();
        renderDiagLabel_->setToolTip(QString());
        return;
    }
    if (tab->isPreparing()) {
        const QString docLabel = tab->hancomLabel().isEmpty() ? QStringLiteral("HWPX") : tab->hancomLabel();
        renderDiagLabel_->setText(QStringLiteral("%1 변환 중...").arg(docLabel));
        renderDiagLabel_->setToolTip(QStringLiteral("%1 문서를 변환하는 중입니다.").arg(docLabel));
        return;
    }
    if (!hasDoc) {
        renderDiagLabel_->setText(QStringLiteral("대기"));
        renderDiagLabel_->setToolTip(QString());
        return;
    }

    Dx12Canvas* c = tab->canvas();
    const bool cpuMode = c->isCpuMode();
    const bool fallback = c->isCurrentPageCpuFallback();
    const bool gpuReady = c->isCurrentPageGpuReady();
    const QString rawReason = c->currentPageFallbackReason();

    QString shortReason;
    if (rawReason.contains(QStringLiteral("mask"), Qt::CaseInsensitive)) {
        shortReason = QStringLiteral("소프트/클립 마스크");
    } else if (rawReason.contains(QStringLiteral("group"), Qt::CaseInsensitive) ||
               rawReason.contains(QStringLiteral("blend"), Qt::CaseInsensitive) ||
               rawReason.contains(QStringLiteral("transparency"), Qt::CaseInsensitive)) {
        shortReason = QStringLiteral("투명도/블렌드");
    } else if (rawReason.contains(QStringLiteral("limit"), Qt::CaseInsensitive) ||
               rawReason.contains(QStringLiteral("memory"), Qt::CaseInsensitive)) {
        shortReason = QStringLiteral("장면 메모리 제한");
    } else if (!rawReason.isEmpty()) {
        shortReason = (rawReason.size() > 24) ? (rawReason.left(24) + QStringLiteral("…")) : rawReason;
    }

    QString summary;
    if (cpuMode) {
        summary = QStringLiteral("CPU 렌더링");
    } else if (fallback) {
        summary = QStringLiteral("CPU 렌더링 · 폴백");
        if (!shortReason.isEmpty()) {
            summary += QStringLiteral(" · ") + shortReason;
        }
    } else if (gpuReady) {
        summary = QStringLiteral("GPU 렌더링 · %1").arg(c->backendLabel());
    } else {
        summary = QStringLiteral("GPU 준비 중");
    }
    if (c->isDocumentNight()) {
        summary += QStringLiteral(" · 야간");
    }
    const QString powerSource = onBattery_ ? QStringLiteral("배터리") : QStringLiteral("전원");
    const QString powerProfile = powerSaver_ ? QStringLiteral("절전") : QStringLiteral("성능");
    summary += QStringLiteral(" · %1 · %2").arg(powerSource, powerProfile);
    renderDiagLabel_->setText(summary);

    const bool cpuPath = cpuMode || fallback;
    QStringList lines;
    lines << (cpuPath
                  ? QStringLiteral("CPU 담당: PDF 해석, 페이지 미리보기 및 타일 래스터화")
                  : QStringLiteral("CPU 담당: PDF 해석, GPU 장면 준비(경로·글리프·그리기 명령)"));
    if (cpuMode) {
        lines << QStringLiteral("GPU 담당: 사용 안 함");
    } else if (cpuPath) {
        lines << QStringLiteral("GPU 담당: 타일 표시 및 합성");
    } else {
        lines << QStringLiteral("GPU 담당: 벡터·텍스트·이미지 그리기, 클리핑 및 합성");
    }
    if (!c->adapterName().isEmpty()) {
        lines << QStringLiteral("GPU 어댑터: %1").arg(c->adapterName());
    }
    if (fallback && !rawReason.isEmpty()) {
        lines << QStringLiteral("폴백 사유: %1").arg(rawReason);
    }
    if (powerSaver_) {
        QStringList causes;
        if (powerEnergySaver_) {
            causes << QStringLiteral("Windows 에너지 절약 모드");
        }
        if (powerEfficiencyOverlay_) {
            causes << QStringLiteral("Windows 전원 모드: 최고의 전원 효율성");
        }
        const QString causeText = causes.isEmpty()
                                      ? QStringLiteral("절전")
                                      : causes.join(QStringLiteral(", "));
        lines << QStringLiteral("전원 상태: %1 · 절전 (%2 — 저전력 GPU·EcoQoS·프리페치 절제)")
                     .arg(powerSource, causeText);
    } else if (onBattery_) {
        lines << QStringLiteral("전원 상태: 배터리 · 성능 (배터리 구동, 저전력 GPU 우선)");
    } else {
        lines << QStringLiteral("전원 상태: 전원 · 성능");
    }
    renderDiagLabel_->setToolTip(lines.join(QLatin1Char('\n')));
}

void MainWindow::showHome() {
    if (presentationActive_) {
        togglePresentationMode();
    }
    if (auto* tab = qobject_cast<ReaderTab*>(tabs_->currentWidget())) {
        homePage_->setCurrentDocName(QFileInfo(tab->displayPath()).fileName());
    } else {
        homePage_->setCurrentDocName(QString());
    }
    homePage_->refresh();
    stack_->setCurrentWidget(homePage_);
    syncToolbar();
}

void MainWindow::showTabs() {
    if (tabs_->count() > 0) {
        stack_->setCurrentWidget(tabs_);
        if (auto* tab = qobject_cast<ReaderTab*>(tabs_->currentWidget())) {
            homePage_->setCurrentDocName(QFileInfo(tab->displayPath()).fileName());
            if (!tab->isSearchOpen()) {
                tab->canvas()->setFocus(Qt::OtherFocusReason);
            }
        }
    } else {
        homePage_->setCurrentDocName(QString());
        stack_->setCurrentWidget(homePage_);
    }
    syncToolbar();
}

ReaderTab* MainWindow::currentTab() const {
    if (stack_->currentWidget() != tabs_) return nullptr;
    return qobject_cast<ReaderTab*>(tabs_->currentWidget());
}

bool MainWindow::openDocument(const QString& path, const ReadingPosition* overrideView) {
    const QString targetCanon = QFileInfo(path).canonicalFilePath();
    for (int i = 0; i < tabs_->count(); ++i) {
        auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(i));
        if (tab && !targetCanon.isEmpty() &&
            QFileInfo(tab->displayPath()).canonicalFilePath() == targetCanon) {
            tabs_->setCurrentIndex(i);
            if (overrideView && overrideView->valid) {
                tab->applyViewState(*overrideView);
            }
            showTabs();
            return true;
        }
    }

    const bool docNight = darkTheme_ && settings_.documentNight();
    auto* tab = new ReaderTab(
        sceneService_, settings_.thumbnailWidth(), cpuDefault_, darkTheme_, docNight, tabs_);
    tab->canvas()->setPowerSaver(powerSaver_);
    tab->canvas()->setMemoryCacheLimitMb(settings_.renderCacheMb());
    tab->canvas()->setContinuousScroll(settings_.pageScrollMode() != QStringLiteral("single"));
    tab->setAnnotationSidecarMode(settings_.annotationSidecarAutosave());
    tab->setSidebarMode(settings_.sidebarMode());
    connect(tab, &ReaderTab::requestOcr, this, [this]() {
        if (fullOcrAct_ && fullOcrAct_->isEnabled()) {
            fullOcrAct_->trigger();
        }
    });
    if (homePage_) {
        const auto entry = homePage_->lookupPreview(path);
        if (entry.status == HomePage::PreviewStatus::Ready && !entry.image.isNull()) {
            tab->setInitialPage0Preview(entry.image);
        }
    }

    QString err;
    if (!tab->openPath(path, &err)) {
        delete tab;
        if (!smokeMode_ && !err.isEmpty() && err != QStringLiteral("암호 입력이 취소되었습니다.")) {
            QMessageBox::warning(this, QStringLiteral("문서 열기 실패"), err);
        }
        return false;
    }
    if (!smokeMode_ && !embeddedMode_) {
        if (overrideView && overrideView->valid) {
            tab->applyViewState(*overrideView);
        } else {
            const ReadingPosition saved = settings_.readingPosition(path);
            if (saved.valid) {
                tab->applyViewState(saved);
            }
        }
    }

    connect(tab, &ReaderTab::tabUpdated, this, [this, tab]() {
        const int idx = tabs_->indexOf(tab);
        if (idx >= 0) {
            tabs_->setTabText(idx, tab->tabTitle(settings_.tabBadgeMode()));
            tabs_->setTabToolTip(idx, QDir::toNativeSeparators(tab->displayPath()));
        }
        syncToolbar();
        scheduleSessionSave();
    });
    connect(tab, &ReaderTab::sidebarModeChanged, this, [this](const QString& mode) {
        if (!smokeMode_ && mode != QStringLiteral("search")) {
            settings_.setSidebarMode(mode);
        }
    });
    connect(tab, &ReaderTab::sidebarWidthChanged, this, [this](int w) {
        if (!smokeMode_) {
            settings_.setThumbnailWidth(w);
        }
    });
    connect(tab, &ReaderTab::openFailed, this, [this, tab](const QString& msg) {
        QMessageBox::warning(this, QStringLiteral("문서 변환 실패"), msg);
        const int idx = tabs_->indexOf(tab);
        if (idx >= 0) {
            onCloseTab(idx);
        }
    });
    connect(tab->canvas(), &Dx12Canvas::statusMessage, this, [this](const QString& msg) {
        statusBar()->showMessage(msg, 4000);
    });
    connect(tab->canvas(), &Dx12Canvas::firstFrameRendered, this,
            [this, tab](const QString& backend, const QString& adapter, bool isDx12,
                        bool gpuScene, const QString& fallbackReason) {
        emit smokeFrameReady(
            tab->canvas()->pageCount(), backend, adapter, isDx12, gpuScene, fallbackReason);
    });

    if (!smokeMode_) {
        settings_.pushRecent(path);
        homePage_->refresh();
    }

    const int idx = tabs_->addTab(tab, tab->tabTitle(settings_.tabBadgeMode()));
    tabs_->setCurrentIndex(idx);
    homePage_->setCurrentDocName(QFileInfo(path).fileName());
    showTabs();
    scheduleSessionSave();
    return true;
}

void MainWindow::onOpenDialog() {
    const QStringList paths = QFileDialog::getOpenFileNames(
        this,
        QStringLiteral("문서 열기"),
        QString(),
        QStringLiteral("지원 문서 (*.pdf *.ai *.eps *.hwp *.hwpx);;PDF 파일 (*.pdf);;Illustrator / EPS (*.ai *.eps);;한글 문서 (*.hwp *.hwpx);;모든 파일 (*.*)")
    );
    for (const QString& path : paths) {
        if (!path.isEmpty()) {
            openDocument(path);
        }
    }
}

void MainWindow::onCloseTab(int index) {
    if (auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(index))) {
        if (!smokeMode_ && !embeddedMode_ && tab->hasUnsavedAnnotations()) {
            tabs_->setCurrentIndex(index);
            const auto btn = QMessageBox::question(
                this, QStringLiteral("저장하지 않은 주석"),
                QStringLiteral("'%1'에 저장하지 않은 주석 변경 사항이 있습니다.\n저장할까요?")
                    .arg(QFileInfo(tab->displayPath()).fileName()),
                QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
            if (btn == QMessageBox::Cancel) return;
            if (btn == QMessageBox::Save && !tab->saveReaderAnnotations()) return;
        }
        const QString p = tab->displayPath();
        if (!p.isEmpty()) {
            const ReadingPosition pos = tab->captureViewState();
            if (!smokeMode_ && !embeddedMode_ && pos.valid) {
                settings_.saveReadingPosition(p, pos);
            }
            for (int i = closedTabs_.size() - 1; i >= 0; --i) {
                if (closedTabs_[i].path == p) closedTabs_.removeAt(i);
            }
            closedTabs_.append(SessionTabState{p, pos, tab->sidebarMode()});
            if (closedTabs_.size() > 16) closedTabs_.removeFirst();
            reopenTabAct_->setEnabled(true);
        }
    }
    QWidget* w = tabs_->widget(index);
    tabs_->removeTab(index);
    delete w;
    if (tabs_->count() == 0) {
        showHome();
    } else {
        if (auto* tab = currentTab()) {
            homePage_->setCurrentDocName(QFileInfo(tab->displayPath()).fileName());
        }
        syncToolbar();
    }
    scheduleSessionSave();
}

void MainWindow::onCurrentTabChanged(int /*index*/) {
    if (auto* tab = currentTab()) {
        homePage_->setCurrentDocName(QFileInfo(tab->displayPath()).fileName());
        if (!tab->isSearchOpen()) {
            tab->canvas()->setFocus(Qt::OtherFocusReason);
        }
    }
    syncToolbar();
    scheduleSessionSave();
}

void MainWindow::onTabBarContextMenu(const QPoint& pos) {
    const int idx = captionTabBar_->tabAt(pos);
    if (idx < 0) return;
    auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(idx));
    if (!tab) return;

    QMenu menu(this);
    QAction* printHereAct = menu.addAction(fluentIcon(QStringLiteral("print")), trKo("인쇄..."));
    printHereAct->setEnabled(tab->canvas()->hasDocument());
    QAction* detachAct = menu.addAction(fluentIcon(QStringLiteral("external")), QStringLiteral("새 창으로 탭 이동"));
    detachAct->setEnabled(!tab->displayPath().isEmpty());
    QAction* revealAct = menu.addAction(
        fluentIcon(QStringLiteral("external")), trKo("탐색기에서 현재 위치 열기"));
    revealAct->setEnabled(!tab->displayPath().isEmpty());
    menu.addSeparator();
    QAction* reopenAct = menu.addAction(QStringLiteral("닫은 탭 다시 열기"));
    reopenAct->setEnabled(!closedTabs_.isEmpty());
    QAction* closeAct = menu.addAction(fluentIcon(QStringLiteral("close")), trKo("탭 닫기"));
    QAction* closeRightAct = menu.addAction(QStringLiteral("오른쪽 탭 닫기"));
    closeRightAct->setEnabled(idx + 1 < tabs_->count());
    QAction* closeOthersAct = menu.addAction(QStringLiteral("다른 탭 모두 닫기"));
    closeOthersAct->setEnabled(tabs_->count() > 1);

    QAction* chosen = menu.exec(captionTabBar_->mapToGlobal(pos));
    if (chosen == printHereAct) {
        tabs_->setCurrentIndex(idx);
        printCurrentDocument();
    } else if (chosen == detachAct) {
        detachTabToNewWindow(idx);
    } else if (chosen == revealAct) {
        revealInExplorer(tab->displayPath());
    } else if (chosen == reopenAct) {
        reopenTabAct_->trigger();
    } else if (chosen == closeAct) {
        onCloseTab(idx);
    } else if (chosen == closeRightAct) {
        for (int i = tabs_->count() - 1; i > idx; --i) {
            onCloseTab(i);
        }
    } else if (chosen == closeOthersAct) {
        for (int i = tabs_->count() - 1; i >= 0; --i) {
            if (i != idx) {
                onCloseTab(i);
            }
        }
    }
}

void MainWindow::syncToolbar() {
    ReaderTab* tab = currentTab();
    const bool onDoc = (stack_->currentWidget() == tabs_);
    const bool hasDoc = tab && tab->canvas()->hasDocument();

    commandBar_->setVisible(onDoc && !commandBarUserHidden_ && !presentationActive_);
    statusBar()->setVisible(onDoc && !presentationActive_);
    if (commandBarToggleAct_) {
        commandBarToggleAct_->blockSignals(true);
        commandBarToggleAct_->setChecked(!commandBarUserHidden_);
        commandBarToggleAct_->blockSignals(false);
    }

    openLocationAct_->setEnabled(tab && !tab->displayPath().isEmpty());
    closeTabAct_->setEnabled(onDoc && tabs_->count() > 0);
    if (printAct_) {
        printAct_->setEnabled(hasDoc);
    }
    const bool editablePdf = hasDoc && tab && !tab->isHwpx() && !isEditorBlocked();
    if (openEditorAct_) openEditorAct_->setEnabled(hasDoc && !isEditorBlocked());
    if (exportPdfAct_) exportPdfAct_->setEnabled(hasDoc && tab && tab->isHwpx());
    if (pageOrganizerAct_) pageOrganizerAct_->setEnabled(editablePdf);
    if (fullOcrAct_) fullOcrAct_->setEnabled(editablePdf);
    if (saveOptionsAct_) saveOptionsAct_->setEnabled(editablePdf);
    copyAct_->setEnabled(hasDoc || qobject_cast<QLineEdit*>(QApplication::focusWidget()) != nullptr);
    if (copyReadingOrderAct_) copyReadingOrderAct_->setEnabled(hasDoc);
    if (highlightAct_) highlightAct_->setEnabled(editablePdf);
    if (noteAct_) noteAct_->setEnabled(editablePdf);
    if (annotUndoAct_) annotUndoAct_->setEnabled(editablePdf && tab->canUndoReaderAnnotation());
    if (annotRedoAct_) annotRedoAct_->setEnabled(editablePdf && tab->canRedoReaderAnnotation());
    if (annotSaveAct_) annotSaveAct_->setEnabled(editablePdf && tab->hasUnsavedAnnotations());
    if (annotSaveAsAct_) annotSaveAsAct_->setEnabled(editablePdf && tab->canUndoReaderAnnotation());
    if (signStampAct_) signStampAct_->setEnabled(editablePdf);
    if (formHighlightAct_) {
        formHighlightAct_->setEnabled(hasDoc && tab && !tab->isHwpx());
        if (tab) {
            formHighlightAct_->blockSignals(true);
            formHighlightAct_->setChecked(tab->isFormHighlightEnabled());
            formHighlightAct_->blockSignals(false);
        }
    }
    if (annotManagerAct_) annotManagerAct_->setEnabled(editablePdf);
    if (addBookmarkAct_) addBookmarkAct_->setEnabled(editablePdf);
    selectAllAct_->setEnabled(hasDoc);
    rotateCcwAct_->setEnabled(hasDoc);
    rotateCwAct_->setEnabled(hasDoc);
    backViewAct_->setEnabled(hasDoc && tab->canNavigateBack());
    forwardViewAct_->setEnabled(hasDoc && tab->canNavigateForward());
    prevAct_->setEnabled(hasDoc);
    nextAct_->setEnabled(hasDoc);
    if (gotoPageAct_) {
        gotoPageAct_->setEnabled(hasDoc);
    }
    zoomOutAct_->setEnabled(hasDoc);
    zoomInAct_->setEnabled(hasDoc);
    zoomOutFineAct_->setEnabled(hasDoc);
    zoomInFineAct_->setEnabled(hasDoc);
    zoomSpin_->setEnabled(hasDoc);
    if (zoomStepOutBtn_) zoomStepOutBtn_->setEnabled(hasDoc);
    if (zoomStepInBtn_) zoomStepInBtn_->setEnabled(hasDoc);
    fitWidthAct_->setEnabled(hasDoc);
    fitPageAct_->setEnabled(hasDoc);
    actualSizeAct_->setEnabled(hasDoc);
    twoPageAct_->setEnabled(hasDoc);
    if (scrollModeRibbonAct_) {
        const bool singleMode = (settings_.pageScrollMode() == QStringLiteral("single"));
        scrollModeRibbonAct_->setEnabled(hasDoc);
        scrollModeRibbonAct_->blockSignals(true);
        scrollModeRibbonAct_->setChecked(singleMode);
        scrollModeRibbonAct_->blockSignals(false);
        scrollModeRibbonAct_->setIcon(fluentIcon(
            singleMode ? QStringLiteral("scroll_single") : QStringLiteral("scroll_continuous")));
        scrollModeRibbonAct_->setToolTip(
            singleMode
                ? QStringLiteral("페이지별 보기 (한 페이지씩) — 클릭하여 연속 스크롤로 전환")
                : QStringLiteral("연속 스크롤 (부드럽게 연결) — 클릭하여 페이지별 보기로 전환"));
    }
    selectToolAct_->setEnabled(hasDoc);
    handAct_->setEnabled(hasDoc);
    searchAct_->setEnabled(hasDoc);
    findNextAct_->setEnabled(hasDoc);
    findPrevAct_->setEnabled(hasDoc);
    favAct_->setEnabled(tab && !tab->displayPath().isEmpty());
    sidebarRibbonBtn_->setEnabled(hasDoc);
    sidebarCycleAct_->setEnabled(hasDoc);
    presentationAct_->setEnabled(hasDoc);

    if (presentationAct_) {
        presentationAct_->blockSignals(true);
        presentationAct_->setChecked(presentationActive_);
        presentationAct_->blockSignals(false);
    }
    if (fullAct_) {
        fullAct_->blockSignals(true);
        fullAct_->setChecked(isFullScreen() && !presentationActive_);
        fullAct_->blockSignals(false);
    }

    if (!tab) {
        setWindowTitle(formatMainWindowTitle());
        if (pageJumpEdit_) pageJumpEdit_->setVisible(false);
        if (pageTotalLabel_) pageTotalLabel_->setText(QString());
        zoomSpin_->blockSignals(true);
        zoomSpin_->setValue(100);
        zoomSpin_->blockSignals(false);
        favAct_->setIcon(fluentIcon(QStringLiteral("star")));
        updateRenderDiagnostics(nullptr, onDoc, false);
        return;
    }

    const int idx = tabs_->indexOf(tab);
    if (idx >= 0) {
        tabs_->setTabText(idx, tab->tabTitle(settings_.tabBadgeMode()));
        tabs_->setTabToolTip(idx, QDir::toNativeSeparators(tab->displayPath()));
    }

    setWindowTitle(formatMainWindowTitle(QFileInfo(tab->displayPath()).fileName()));

    const bool isFav = settings_.isFavorite(tab->displayPath());
    favAct_->setIcon(isFav
                         ? fluentIcon(QStringLiteral("star_filled"), QColor(QStringLiteral("#0f6cbd")))
                         : fluentIcon(QStringLiteral("star")));
    favAct_->setToolTip(isFav ? trKo("즐겨찾기에서 제거") : trKo("즐겨찾기 추가"));

    if (tab->isPreparing()) {
        if (pageJumpEdit_) pageJumpEdit_->setVisible(false);
        if (pageTotalLabel_) pageTotalLabel_->setText(QStringLiteral(" 변환 중 "));
        updateRenderDiagnostics(tab, onDoc, false);
        return;
    }

    if (!hasDoc) {
        if (pageJumpEdit_) pageJumpEdit_->setVisible(false);
        if (pageTotalLabel_) pageTotalLabel_->setText(QString());
        updateRenderDiagnostics(tab, onDoc, false);
        return;
    }

    Dx12Canvas* c = tab->canvas();
    const int pageCount = std::max(1, c->pageCount());
    const int curPage1 = c->currentPage() + 1;
    if (pageJumpValidator_) {
        pageJumpValidator_->setTop(pageCount);
    }
    if (pageJumpEdit_) {
        pageJumpEdit_->setVisible(true);
        if (!pageJumpEdit_->hasFocus()) {
            pageJumpEdit_->setText(QString::number(curPage1));
        }
    }
    if (pageTotalLabel_) {
        pageTotalLabel_->setText(QStringLiteral(" / %1 ").arg(pageCount));
    }

    zoomSpin_->blockSignals(true);
    zoomSpin_->setValue(std::clamp(qRound(c->zoom() * 100.0), 25, 3200));
    zoomSpin_->blockSignals(false);

    twoPageAct_->blockSignals(true);
    twoPageAct_->setChecked(c->isTwoPageMode());
    twoPageAct_->blockSignals(false);

    const bool hand = (c->toolMode() == Dx12Canvas::ToolMode::HandPan);
    selectToolAct_->blockSignals(true);
    handAct_->blockSignals(true);
    selectToolAct_->setChecked(!hand);
    handAct_->setChecked(hand);
    selectToolAct_->blockSignals(false);
    handAct_->blockSignals(false);

    updateRenderDiagnostics(tab, onDoc, true);
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event) {
    if (event->mimeData()->hasUrls()) {
        for (const QUrl& url : event->mimeData()->urls()) {
            if (url.isLocalFile() && isSupportedDocument(url.toLocalFile())) {
                event->acceptProposedAction();
                return;
            }
        }
    }
}

void MainWindow::dropEvent(QDropEvent* event) {
    for (const QUrl& url : event->mimeData()->urls()) {
        if (url.isLocalFile() && isSupportedDocument(url.toLocalFile())) {
            openDocument(url.toLocalFile());
        }
    }
}

bool MainWindow::isMsixPackagedHint() {
    return isMsixPackagedShell();
}

QJsonObject MainWindow::runParitySmoke(
    const QString& pdfPath, const QString& scanPdfPath, const QString& uiLang) {
    QJsonObject out;
    auto pump = [](int ms) {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < ms) {
            QApplication::processEvents(QEventLoop::AllEvents, 25);
            QThread::msleep(10);
        }
    };
    const bool opened = openDocument(pdfPath);
    out.insert(QStringLiteral("opened"), opened);
    if (!opened || !currentTab()) {
        out.insert(QStringLiteral("ok"), false);
        out.insert(QStringLiteral("error"), QStringLiteral("Failed to open PDF for parity smoke"));
        return out;
    }
    pump(200);
    ReaderTab* tab = currentTab();
    const int pageCount = tab->canvas()->pageCount();
    out.insert(QStringLiteral("pages"), pageCount);

    // 1. i18n
    out.insert(QStringLiteral("uiLanguage"), uiLang);
    out.insert(QStringLiteral("trFileMenu"), trKo("파일(&F)"));
    out.insert(QStringLiteral("trEditMenu"), trKo("편집(&E)"));
    out.insert(QStringLiteral("trViewMenu"), trKo("보기(&V)"));
    out.insert(QStringLiteral("trHelpMenu"), trKo("도움말(&H)"));
    out.insert(QStringLiteral("qtSaveButton"), QCoreApplication::translate("QPlatformTheme", "Save"));
    out.insert(QStringLiteral("menuBarFirst"),
               (menuBar_ && !menuBar_->actions().isEmpty()) ? menuBar_->actions().first()->text() : QString());

    // 2. Live renderer switch & cache settings
    selectRenderBackend(QStringLiteral("cpu"));
    const bool cpuAfterSwitch = tab->canvas()->isCpuMode();
    selectRenderBackend(QStringLiteral("auto"));
    const bool gpuAfterSwitch = !tab->canvas()->isCpuMode();
    applyRenderCacheSetting(512);
    const int appliedCacheMb = tab->canvas()->memoryCacheLimitMb();
    out.insert(QStringLiteral("rendererSwitchedToCpu"), cpuAfterSwitch);
    out.insert(QStringLiteral("rendererSwitchedBack"), gpuAfterSwitch);
    out.insert(QStringLiteral("renderCacheMbApplied"), appliedCacheMb);
    out.insert(QStringLiteral("cacheMenuPresent"), !renderCacheActs_.isEmpty() && !diskCacheActs_.isEmpty());

    // 3. Appearance & document night
    applyAppearanceChoice(QStringLiteral("dark"));
    const bool darkDoc = darkTheme_ && tab->canvas()->isDocumentNight();
    applyAppearanceChoice(QStringLiteral("dark_ui"));
    const bool darkUiOnly = darkTheme_ && !tab->canvas()->isDocumentNight();
    applyAppearanceChoice(QStringLiteral("light"));
    const bool lightOk = !darkTheme_ && !tab->canvas()->isDocumentNight();
    out.insert(QStringLiteral("appearanceDarkDoc"), darkDoc);
    out.insert(QStringLiteral("appearanceDarkUiOnly"), darkUiOnly);
    out.insert(QStringLiteral("appearanceLight"), lightOk);

    // 4. Navigation history, view rotation & reopen closed tab
    if (pageCount >= 2) {
        tab->goToPageWithHistory(1);
    }
    const int pageAfterJump = tab->canvas()->currentPage();
    tab->navigateHistory(true);
    const int pageAfterBack = tab->canvas()->currentPage();
    tab->navigateHistory(false);
    const int pageAfterForward = tab->canvas()->currentPage();
    tab->canvas()->rotateViewCw();
    const int rotAfterCw = tab->canvas()->viewRotation();
    out.insert(QStringLiteral("pageAfterJump"), pageAfterJump);
    out.insert(QStringLiteral("pageAfterBack"), pageAfterBack);
    out.insert(QStringLiteral("pageAfterForward"), pageAfterForward);
    out.insert(QStringLiteral("rotationAfterCw"), rotAfterCw);

    onCloseTab(0);
    const int tabsAfterClose = tabs_->count();
    if (reopenTabAct_ && reopenTabAct_->isEnabled()) {
        reopenTabAct_->trigger();
    }
    pump(200);
    const int tabsAfterReopen = tabs_->count();
    tab = currentTab();
    out.insert(QStringLiteral("tabsAfterClose"), tabsAfterClose);
    out.insert(QStringLiteral("tabsAfterReopen"), tabsAfterReopen);

    // 5. Search & thumbnail filtering
    int hitCount = 0;
    int filteredThumbCount = 0;
    int unfilteredThumbCount = 0;
    if (tab) {
        tab->runSearchForSmoke(QStringLiteral("Page 2"));
        for (int i = 0; i < 60 && tab->searchHitCount() == 0; ++i) {
            pump(50);
        }
        hitCount = tab->searchHitCount();
        tab->setSearchThumbnailFilter(true);
        pump(50);
        filteredThumbCount = tab->visibleThumbnailCount();
        tab->closeSearch();
        pump(50);
        unfilteredThumbCount = tab->visibleThumbnailCount();
    }
    out.insert(QStringLiteral("searchHitCount"), hitCount);
    out.insert(QStringLiteral("filteredThumbCount"), filteredThumbCount);
    out.insert(QStringLiteral("unfilteredThumbCount"), unfilteredThumbCount);

    // 6. Scanned PDF OCR offer banner
    bool scanOcrOffer = false;
    if (!scanPdfPath.isEmpty() && openDocument(scanPdfPath)) {
        pump(150);
        if (auto* scanTab = currentTab()) {
            scanTab->runSearchForSmoke(QStringLiteral("missing_text_query"));
            for (int i = 0; i < 60 && !scanTab->isSearchOcrOfferVisible(); ++i) {
                pump(50);
            }
            scanOcrOffer = scanTab->isSearchOcrOfferVisible();
            onCloseTab(tabs_->indexOf(scanTab));
        }
    }
    out.insert(QStringLiteral("scanOcrOfferVisible"), scanOcrOffer);

    // 7. Reader annotation sidecar autosave (non-modifying original PDF)
    bool sidecarExists = false;
    bool sidecarValid = false;
    bool origPdfUnchanged = false;
    bool unsavedAfterSidecar = true;
    bool sidecarRestoredOnReopen = false;
    tab = currentTab();
    if (tab) {
        const QString origHash = ReaderTab::sha256FileHex(pdfPath);
        tab->setAnnotationSidecarMode(true);
        const bool opOk = tab->applyReaderAnnotationOp(
            QJsonObject{
                {QStringLiteral("action"), QStringLiteral("note")},
                {QStringLiteral("page"), 0},
                {QStringLiteral("x"), 48.0},
                {QStringLiteral("y"), 64.0},
                {QStringLiteral("text"), QStringLiteral("Parity Sidecar Note")},
            },
            QStringLiteral("note added"));
        const QString sidecarPath = tab->annotationSidecarPath();
        sidecarExists = opOk && QFileInfo::exists(sidecarPath);
        if (sidecarExists) {
            QFile sf(sidecarPath);
            if (sf.open(QIODevice::ReadOnly)) {
                const QJsonObject sc = QJsonDocument::fromJson(sf.readAll()).object();
                sidecarValid = sc.value(QStringLiteral("format")).toString() == QLatin1String("spdf-annotations") &&
                               sc.value(QStringLiteral("version")).toInt() == 1 &&
                               sc.value(QStringLiteral("source_sha256")).toString() == origHash &&
                               !sc.value(QStringLiteral("operations")).toArray().isEmpty();
            }
        }
        origPdfUnchanged = (ReaderTab::sha256FileHex(pdfPath) == origHash);
        unsavedAfterSidecar = tab->hasUnsavedAnnotations();
        onCloseTab(tabs_->indexOf(tab));
        if (openDocument(pdfPath)) {
            pump(150);
            if (auto* reopened = currentTab()) {
                sidecarRestoredOnReopen = (reopened->annotationHistoryCount() >= 1);
            }
        }
    }
    out.insert(QStringLiteral("sidecarExists"), sidecarExists);
    out.insert(QStringLiteral("sidecarValid"), sidecarValid);
    out.insert(QStringLiteral("originalPdfUnchanged"), origPdfUnchanged);
    out.insert(QStringLiteral("unsavedAfterSidecar"), unsavedAfterSidecar);
    out.insert(QStringLiteral("sidecarRestoredOnReopen"), sidecarRestoredOnReopen);

    // 8. Policy flags
    out.insert(QStringLiteral("embedded"), embeddedMode_);
    out.insert(QStringLiteral("readOnly"), readOnlyMode_);
    out.insert(QStringLiteral("updaterEnabled"), isUpdaterEnabled());
    out.insert(QStringLiteral("editorBlocked"), isEditorBlocked());
    out.insert(QStringLiteral("ok"), true);
    return out;
}
