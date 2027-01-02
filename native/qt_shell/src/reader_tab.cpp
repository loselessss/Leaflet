#include "reader_tab.h"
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
#include "windows_save_dialog.h"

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
#include <QStyleOptionSlider>
#include <QStyleOptionViewItem>
#include <QStyledItemDelegate>
#include <QTransform>
#include <QTabBar>
#include <QTabWidget>
#include <QTextBrowser>
#include <QThread>
#include <QThreadPool>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QUrl>
#include <QUuid>
#include <QVBoxLayout>
#include <QVersionNumber>
#include <algorithm>
#include <functional>
#include <cmath>
#include <stack>
#include <windows.h>

#ifndef LEAFLET_APP_VERSION
#define LEAFLET_APP_VERSION "1.45.2"
#endif

class CanvasRulerWidget : public QWidget {
public:
    explicit CanvasRulerWidget(Qt::Orientation orientation, QWidget* parent = nullptr)
        : QWidget(parent), orientation_(orientation) {
        if (orientation_ == Qt::Horizontal) {
            setFixedHeight(22);
            setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        } else {
            setFixedWidth(22);
            setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
        }
        setAttribute(Qt::WA_OpaquePaintEvent, true);
    }

    void setMetrics(double originPx, double pageSpanPx, double pxPerMm, bool hasDoc) {
        if (std::fabs(originPx_ - originPx) < 0.05 &&
            std::fabs(pageSpanPx_ - pageSpanPx) < 0.05 &&
            std::fabs(pxPerMm_ - pxPerMm) < 1e-4 &&
            hasDoc_ == hasDoc) {
            return;
        }
        originPx_ = originPx;
        pageSpanPx_ = pageSpanPx;
        pxPerMm_ = pxPerMm;
        hasDoc_ = hasDoc;
        update();
    }

    void setCursorPos(double posPx) {
        if (std::fabs(cursorPx_ - posPx) < 0.5) return;
        cursorPx_ = posPx;
        if (isVisible()) update();
    }

    void setDarkTheme(bool dark) {
        if (darkTheme_ == dark) return;
        darkTheme_ = dark;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        const bool horiz = (orientation_ == Qt::Horizontal);
        const int len = horiz ? width() : height();
        const int thick = horiz ? height() : width();

        const QColor bg = darkTheme_ ? QColor("#252526") : QColor("#f3f3f3");
        const QColor pageBg = darkTheme_ ? QColor("#2f2f32") : QColor("#ffffff");
        const QColor border = darkTheme_ ? QColor("#3e3e42") : QColor("#d4d4d4");
        const QColor tickCol = darkTheme_ ? QColor("#a1a1aa") : QColor("#5f6368");
        const QColor textCol = darkTheme_ ? QColor("#d4d4d8") : QColor("#3c4043");
        const QColor cursorCol = darkTheme_ ? QColor("#60a5fa") : QColor("#0078d4");

        p.fillRect(rect(), bg);
        if (hasDoc_ && pageSpanPx_ > 0.0) {
            const int s0 = std::max(0, static_cast<int>(std::floor(originPx_)));
            const int s1 = std::min(len, static_cast<int>(std::ceil(originPx_ + pageSpanPx_)));
            if (s1 > s0) {
                if (horiz) p.fillRect(s0, 0, s1 - s0, thick, pageBg);
                else p.fillRect(0, s0, thick, s1 - s0, pageBg);
            }
        }

        if (hasDoc_ && pxPerMm_ > 0.05) {
            double minor = 10.0, mid = 50.0, major = 100.0;
            if (pxPerMm_ >= 6.0) {
                minor = 1.0; mid = 5.0; major = 10.0;
            } else if (pxPerMm_ >= 2.2) {
                minor = 2.0; mid = 10.0; major = 20.0;
            } else if (pxPerMm_ >= 0.9) {
                minor = 5.0; mid = 10.0; major = 50.0;
            }

            QFont f = font();
            f.setPixelSize(9);
            p.setFont(f);

            const double stepPx = minor * pxPerMm_;
            const int startIdx = static_cast<int>(std::floor((0.0 - originPx_) / stepPx)) - 1;
            const int endIdx = static_cast<int>(std::ceil((static_cast<double>(len) - originPx_) / stepPx)) + 1;
            for (int i = startIdx; i <= endIdx; ++i) {
                const double mm = i * minor;
                const double pos = originPx_ + mm * pxPerMm_;
                if (pos < -24.0 || pos > static_cast<double>(len) + 24.0) continue;
                const auto isMult = [](double val, double div) {
                    const double r = std::fabs(std::fmod(val, div));
                    return r < 1e-4 || std::fabs(div - r) < 1e-4;
                };
                const bool isMajor = isMult(mm, major);
                const bool isMid = !isMajor && isMult(mm, mid);
                const int tickLen = isMajor ? 11 : (isMid ? 7 : 4);
                const int ipos = static_cast<int>(std::lround(pos));

                p.setPen(tickCol);
                if (horiz) {
                    p.drawLine(ipos, thick - 1, ipos, thick - 1 - tickLen);
                    if (isMajor) {
                        p.setPen(textCol);
                        p.drawText(ipos + 2, 10, QString::number(static_cast<int>(std::lround(mm))));
                    }
                } else {
                    p.drawLine(thick - 1, ipos, thick - 1 - tickLen, ipos);
                    if (isMajor) {
                        p.save();
                        p.translate(10, ipos - 2);
                        p.rotate(-90.0);
                        p.setPen(textCol);
                        p.drawText(0, 0, QString::number(static_cast<int>(std::lround(mm))));
                        p.restore();
                    }
                }
            }
        }

        if (cursorPx_ >= 0.0 && cursorPx_ <= static_cast<double>(len)) {
            const int cp = static_cast<int>(std::lround(cursorPx_));
            p.setPen(QPen(cursorCol, 1.0));
            if (horiz) p.drawLine(cp, 0, cp, thick);
            else p.drawLine(0, cp, thick, cp);
        }

        p.setPen(border);
        if (horiz) p.drawLine(0, thick - 1, len, thick - 1);
        else p.drawLine(thick - 1, 0, thick - 1, len);
    }

private:
    Qt::Orientation orientation_;
    double originPx_ = 0.0;
    double pageSpanPx_ = 0.0;
    double pxPerMm_ = 72.0 / 25.4;
    double cursorPx_ = -1.0;
    bool darkTheme_ = false;
    bool hasDoc_ = false;
};

namespace {

QRectF rotateNormRect(const QRectF& nr, int viewRotation) {
    const QRectF r = nr.normalized();
    const int rot = ((viewRotation % 360) + 360) % 360;
    if (rot == 90) {
        return QRectF(1.0 - r.bottom(), r.left(), r.height(), r.width());
    }
    if (rot == 180) {
        return QRectF(1.0 - r.right(), 1.0 - r.bottom(), r.width(), r.height());
    }
    if (rot == 270) {
        return QRectF(r.top(), 1.0 - r.right(), r.height(), r.width());
    }
    return r;
}

QPointF unrotateNormPoint(const QPointF& p, int viewRotation) {
    const int rot = ((viewRotation % 360) + 360) % 360;
    if (rot == 90) {
        return QPointF(p.y(), 1.0 - p.x());
    }
    if (rot == 180) {
        return QPointF(1.0 - p.x(), 1.0 - p.y());
    }
    if (rot == 270) {
        return QPointF(1.0 - p.y(), p.x());
    }
    return p;
}

class SearchTickScrollBar : public QScrollBar {
public:
    explicit SearchTickScrollBar(QWidget* parent = nullptr)
        : QScrollBar(Qt::Vertical, parent) {}

    void setHitPages(const QSet<int>& pages, int totalPages, bool active) {
        hitPages_ = pages;
        totalPages_ = totalPages;
        active_ = active;
        update();
    }

protected:
    void paintEvent(QPaintEvent* event) override {
        QScrollBar::paintEvent(event);
        if (!active_ || totalPages_ <= 0 || hitPages_.isEmpty()) return;
        QStyleOptionSlider opt;
        initStyleOption(&opt);
        const QRect groove = style()->subControlRect(QStyle::CC_ScrollBar, &opt, QStyle::SC_ScrollBarGroove, this);
        if (groove.height() <= 4 || groove.width() <= 4) return;
        QPainter p(this);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(226, 33, 50, 210));
        const int x0 = groove.left() + 2;
        const int tickW = std::max(2, groove.width() - 4);
        for (int page : hitPages_) {
            if (page < 0 || page >= totalPages_) continue;
            const double frac = (static_cast<double>(page) + 0.5) / static_cast<double>(totalPages_);
            const int y = std::clamp(groove.top() + qRound(frac * groove.height()) - 1,
                                     groove.top(), groove.bottom() - 1);
            p.drawRect(x0, y, tickW, 2);
        }
    }

private:
    QSet<int> hitPages_;
    int totalPages_ = 0;
    bool active_ = false;
};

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

namespace {
QThreadPool& searchThreadPool() {
    static QThreadPool* pool = nullptr;
    if (!pool) {
        pool = new QThreadPool(qApp);
        pool->setMaxThreadCount(1);
        pool->setExpiryTimeout(15000);
        if (qApp) {
            QObject::connect(qApp, &QCoreApplication::aboutToQuit, pool, [poolPtr = pool]() {
                poolPtr->clear();
                poolPtr->waitForDone(3000);
            });
        }
    }
    return *pool;
}

struct SearchDocGuard {
    void* handle = nullptr;
    ~SearchDocGuard() {
        if (handle) PdfBridge::instance().closeSearchDocument(handle);
    }
};
} // namespace

class SearchTask : public QRunnable {
public:
    SearchTask(QPointer<ReaderTab> tab, int gen, std::shared_ptr<std::atomic<int>> genToken,
               QString path, QVector<QSizeF> pageSizes, int currentPage, QString query,
               QHash<int, QVector<ReaderTab::InMemoryOcrItem>> ocrSnapshot = {})
        : tab_(std::move(tab))
        , gen_(gen)
        , genToken_(std::move(genToken))
        , path_(std::move(path))
        , pageSizes_(std::move(pageSizes))
        , currentPage_(currentPage)
        , query_(std::move(query))
        , ocrSnapshot_(std::move(ocrSnapshot)) {}

    void run() override {
        if (isCancelled()) return;
        QVector<Dx12Canvas::SearchHit> hits;
        const int pageCount = pageSizes_.size();
        constexpr int totalHitsCap = 1000;
        constexpr int kChunkPages = 1;

        SearchDocGuard guard;
        guard.handle = PdfBridge::instance().openSearchDocument(path_);

        int lastReportedPage = 0;
        for (int p = 0; p < pageCount && hits.size() < totalHitsCap; p += kChunkPages) {
            if (isCancelled()) return;
            const int endP = std::min(pageCount, p + kChunkPages);
            if (guard.handle) {
                const QVector<PdfSearchHit> chunk = PdfBridge::instance().searchChunk(
                    guard.handle, query_, p, endP, totalHitsCap - hits.size());
                for (const PdfSearchHit& h : chunk) {
                    hits.append(Dx12Canvas::SearchHit{h.pageIndex, h.rect});
                    if (hits.size() >= totalHitsCap) break;
                }
            } else {
                for (int sub = p; sub < endP && hits.size() < totalHitsCap; ++sub) {
                    if (isCancelled()) return;
                    const QVector<QRectF> rects = PdfBridge::instance().searchPage(path_, sub, query_);
                    for (const QRectF& r : rects) {
                        hits.append(Dx12Canvas::SearchHit{sub, r});
                        if (hits.size() >= totalHitsCap) break;
                    }
                }
            }
            if (endP < pageCount && endP - lastReportedPage >= 16) {
                lastReportedPage = endP;
                QPointer<ReaderTab> tab = tab_;
                const int gen = gen_;
                QMetaObject::invokeMethod(
                    qApp,
                    [tab, gen, endP, pageCount]() {
                        if (tab) tab->applySearchProgress(gen, endP, pageCount);
                    },
                    Qt::QueuedConnection);
            }
            // Release mutex window so the GUI thread (hover links/selection/clicks) stays responsive.
            if (endP < pageCount && hits.size() < totalHitsCap) {
                QThread::msleep(1);
            }
        }
        if (isCancelled()) return;

        if (!ocrSnapshot_.isEmpty() && hits.size() < totalHitsCap && !query_.isEmpty()) {
            QSet<int> nativeHitPages;
            for (const Dx12Canvas::SearchHit& h : hits) nativeHitPages.insert(h.pageIndex);
            const QString qLower = query_.toCaseFolded();
            const int qLen = qLower.size();
            for (int p = 0; p < pageCount && hits.size() < totalHitsCap; ++p) {
                if (isCancelled()) return;
                if (nativeHitPages.contains(p)) continue;
                const auto it = ocrSnapshot_.constFind(p);
                if (it == ocrSnapshot_.cend()) continue;
                for (const ReaderTab::InMemoryOcrItem& item : it.value()) {
                    if (item.text.isEmpty() || !item.rect.isValid()) continue;
                    const QString tLower = item.text.toCaseFolded();
                    int from = 0;
                    const int tLen = tLower.size();
                    while (from <= tLen - qLen && hits.size() < totalHitsCap) {
                        const int pos = tLower.indexOf(qLower, from);
                        if (pos < 0) break;
                        QRectF hr = item.rect;
                        if (tLen > qLen && item.rect.width() > 1.0) {
                            const double x0 = item.rect.left() + item.rect.width() * (static_cast<double>(pos) / tLen);
                            const double x1 = item.rect.left() + item.rect.width() * (static_cast<double>(pos + qLen) / tLen);
                            hr = QRectF(QPointF(x0, item.rect.top()), QPointF(x1, item.rect.bottom()));
                        }
                        hits.append(Dx12Canvas::SearchHit{p, hr});
                        from = pos + std::max(1, qLen);
                    }
                }
            }
            std::sort(hits.begin(), hits.end(), [](const Dx12Canvas::SearchHit& a, const Dx12Canvas::SearchHit& b) {
                if (a.pageIndex != b.pageIndex) return a.pageIndex < b.pageIndex;
                if (std::abs(a.rect.top() - b.rect.top()) > 2.0) return a.rect.top() < b.rect.top();
                return a.rect.left() < b.rect.left();
            });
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
                if (isCancelled()) return;
                if (ocrSnapshot_.contains(p)) continue;
                const QSizeF sz = pageSizes_[p];
                const PdfSelection sel = PdfBridge::instance().selectText(
                    path_, p, QPointF(0.0, 0.0),
                    QPointF(std::max(1.0, sz.width()), std::max(1.0, sz.height())));
                if (!sel.text.trimmed().isEmpty()) {
                    likelyScanned = false;
                    break;
                }
            }
            if (likelyScanned && ocrSnapshot_.size() >= pageCount) {
                likelyScanned = false;
            }
        }
        if (isCancelled()) return;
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
    bool isCancelled() const {
        return !genToken_ || genToken_->load(std::memory_order_relaxed) != gen_;
    }

    QPointer<ReaderTab> tab_;
    int gen_;
    std::shared_ptr<std::atomic<int>> genToken_;
    QString path_;
    QVector<QSizeF> pageSizes_;
    int currentPage_;
    QString query_;
    QHash<int, QVector<ReaderTab::InMemoryOcrItem>> ocrSnapshot_;
};

} // namespace

class OutlineTreeWidget : public QTreeWidget {
public:
    std::function<void()> onOrderDropped;

    explicit OutlineTreeWidget(QWidget* parent = nullptr) : QTreeWidget(parent) {
        setObjectName(QStringLiteral("bookmarkTree"));
        setHeaderHidden(true);
        setIndentation(14);
        setAnimated(true);
        setEditTriggers(QAbstractItemView::EditKeyPressed);
        setDefaultDropAction(Qt::MoveAction);
    }

    void setReorderEnabled(bool on) {
        setDragEnabled(on);
        setAcceptDrops(on);
        setDropIndicatorShown(on);
        setDragDropMode(on ? QAbstractItemView::InternalMove : QAbstractItemView::NoDragDrop);
    }

protected:
    void dropEvent(QDropEvent* event) override {
        QTreeWidget::dropEvent(event);
        if (event->isAccepted() && onOrderDropped) {
            QTimer::singleShot(0, this, [fn = onOrderDropped]() { fn(); });
        }
    }
};

class ThumbnailList : public QListWidget {
public:
    std::function<void(int, QPointF)> onNavigateFraction;
    std::function<void(int, int)> onSearchHitClicked;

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
        searchScrollBar_ = new SearchTickScrollBar(this);
        setVerticalScrollBar(searchScrollBar_);
        setItemDelegate(new ThumbnailDelegate(this, this));
    }

    int viewportPage() const { return viewportPage_; }
    QRectF viewportRect() const { return viewportRect_; }
    int secondaryHighlightPage() const { return secondaryHighlightPage_; }
    void setSecondaryHighlightPage(int page) {
        if (secondaryHighlightPage_ == page) return;
        const int prev = secondaryHighlightPage_;
        secondaryHighlightPage_ = page;
        if (prev >= 0 && prev < count()) {
            if (QListWidgetItem* it = item(prev)) viewport()->update(visualItemRect(it));
        }
        if (page >= 0 && page < count()) {
            if (QListWidgetItem* it = item(page)) viewport()->update(visualItemRect(it));
        }
    }
    int searchHitRotation() const { return searchHitRotation_; }
    int viewRotation() const { return searchHitRotation_; }
    bool hasActiveSearchOverlay() const { return !searchHitsByPage_.isEmpty(); }
    QVector<QRectF> searchHitsForPage(int page) const { return searchHitsByPage_.value(page); }

    QVector<QRectF> rotatedHitRectsInImage(int row) const {
        QVector<QRectF> out;
        const QVector<QRectF> normHits = searchHitsByPage_.value(row);
        if (normHits.isEmpty()) return out;
        const QRectF imgRect = imageRectForRow(row);
        if (imgRect.isEmpty()) return out;
        out.reserve(normHits.size());
        for (const QRectF& nr : normHits) {
            const QRectF rn = rotateNormRect(nr, searchHitRotation_);
            out.append(QRectF(
                imgRect.left() + rn.left() * imgRect.width(),
                imgRect.top() + rn.top() * imgRect.height(),
                std::max(3.0, rn.width() * imgRect.width()),
                std::max(3.0, rn.height() * imgRect.height())));
        }
        return out;
    }

    void syncScrollBarTicks() {
        if (!searchScrollBar_) return;
        QSet<int> pages;
        for (auto it = searchHitsByPage_.constBegin(); it != searchHitsByPage_.constEnd(); ++it) {
            if (!it.value().isEmpty()) pages.insert(it.key());
        }
        searchScrollBar_->setHitPages(pages, count(), !filterActive_ && !pages.isEmpty());
    }

    void setSearchHitOverlay(const QHash<int, QVector<QRectF>>& normHits, int viewRotation) {
        searchHitsByPage_ = normHits;
        const int rot = ((viewRotation % 360) + 360) % 360;
        const bool rotChanged = (searchHitRotation_ != rot);
        searchHitRotation_ = rot;
        if (rotChanged) updateItemSizes(false);
        syncScrollBarTicks();
        viewport()->update();
    }

    void setSearchHitRotation(int viewRotation) {
        setViewRotation(viewRotation);
    }

    void setViewRotation(int viewRotation) {
        const int rot = ((viewRotation % 360) + 360) % 360;
        if (searchHitRotation_ == rot) return;
        searchHitRotation_ = rot;
        updateItemSizes(false);
        viewport()->update();
    }

    void setPageFilter(const QSet<int>& pages) {
        const QSignalBlocker blocker(this);
        filterActive_ = true;
        filteredPages_ = pages;
        for (int row = 0; row < count(); ++row) {
            setRowHidden(row, !pages.contains(row));
        }
        syncScrollBarTicks();
        doItemsLayout();
    }

    void clearPageFilter() {
        if (!filterActive_) return;
        const QSignalBlocker blocker(this);
        filterActive_ = false;
        filteredPages_.clear();
        for (int row = 0; row < count(); ++row) {
            setRowHidden(row, false);
        }
        syncScrollBarTicks();
        doItemsLayout();
    }

    int renderedVisibleThumbnailCount() const {
        int rendered = 0;
        for (int row = 0; row < count(); ++row) {
            if (!isRowHidden(row)) {
                if (const QListWidgetItem* it = item(row)) {
                    if (!it->data(Qt::UserRole).value<QImage>().isNull()) {
                        ++rendered;
                    }
                }
            }
        }
        return rendered;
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

    void updateItemSizes(bool immediateLayout = false) {
        if (updatingItemSizes_) return;
        updatingItemSizes_ = true;
        const int sbW = style() ? style()->pixelMetric(QStyle::PM_ScrollBarExtent) : 16;
        const int stableW = std::max(80, width() - frameWidth() * 2 - sbW);
        const int itemW = std::max(60, stableW - spacing() * 2);
        const int imgW = std::max(40, itemW - ThumbnailDelegate::kPadX * 2);
        bool changed = false;
        for (int row = 0; row < count(); ++row) {
            if (QListWidgetItem* it = item(row)) {
                const double aspectRaw = it->data(Qt::UserRole + 1).toDouble();
                double aspect = (aspectRaw > 0.05) ? aspectRaw : 1.414;
                if (searchHitRotation_ == 90 || searchHitRotation_ == 270) {
                    aspect = 1.0 / aspect;
                }
                const int imgH = std::clamp(qRound(imgW * aspect), 32, qRound(imgW * 2.2));
                const QSize nextHint(itemW, imgH + ThumbnailDelegate::kExtraVertical);
                if (it->sizeHint() != nextHint) {
                    it->setSizeHint(nextHint);
                    changed = true;
                }
            }
        }
        if (changed) {
            if (immediateLayout) {
                doItemsLayout();
            } else {
                scheduleDelayedItemsLayout();
            }
        }
        updatingItemSizes_ = false;
    }

protected:
    void resizeEvent(QResizeEvent* event) override {
        QListWidget::resizeEvent(event);
        updateItemSizes(false);
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && hasActiveSearchOverlay()) {
            if (QListWidgetItem* it = itemAt(event->position().toPoint())) {
                const int r = row(it);
                const QVector<QRectF> rects = rotatedHitRectsInImage(r);
                if (!rects.isEmpty()) {
                    const QPointF pos = event->position();
                    int bestHit = -1;
                    for (int i = 0; i < rects.size(); ++i) {
                        if (rects[i].adjusted(-4.0, -4.0, 4.0, 4.0).contains(pos)) {
                            bestHit = i;
                            break;
                        }
                    }
                    if (bestHit < 0) {
                        double bestDist = 1e30;
                        bestHit = 0;
                        for (int i = 0; i < rects.size(); ++i) {
                            const QPointF d = pos - rects[i].center();
                            const double dist = d.x() * d.x() + d.y() * d.y();
                            if (dist < bestDist) {
                                bestDist = dist;
                                bestHit = i;
                            }
                        }
                    }
                    {
                        const QSignalBlocker blocker(this);
                        setCurrentRow(r);
                    }
                    if (onSearchHitClicked) {
                        onSearchHitClicked(r, bestHit);
                    }
                    event->accept();
                    return;
                }
            }
        }
        if (event->button() == Qt::LeftButton && !hasActiveSearchOverlay() &&
            !viewportRect_.isEmpty() && viewportPage_ >= 0) {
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
        if (hasActiveSearchOverlay()) {
            bool overHit = false;
            if (QListWidgetItem* it = itemAt(event->position().toPoint())) {
                const int r = row(it);
                const QVector<QRectF> rects = rotatedHitRectsInImage(r);
                if (!rects.isEmpty()) {
                    overHit = true;
                }
            }
            if (overHit) {
                setCursor(Qt::PointingHandCursor);
            } else if (cursor().shape() == Qt::PointingHandCursor ||
                       cursor().shape() == Qt::OpenHandCursor) {
                unsetCursor();
            }
            QListWidget::mouseMoveEvent(event);
            return;
        }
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
        const QRectF rotVf = rotateNormRect(viewportRect_, searchHitRotation_);
        const double mw = std::max(4.0, rotVf.width() * imgRect.width());
        const double mh = std::max(4.0, rotVf.height() * imgRect.height());
        return QRectF(
            imgRect.left() + rotVf.x() * imgRect.width(),
            imgRect.top() + rotVf.y() * imgRect.height(),
            mw,
            mh);
    }

    void navigateMarkerTo(const QPointF& pos, const QRectF& imgRect) {
        if (!onNavigateFraction || viewportRect_.isEmpty()) return;
        const QRectF rotVf = rotateNormRect(viewportRect_, searchHitRotation_);
        const double fx = (pos.x() - imgRect.left()) / std::max(1.0, imgRect.width());
        const double fy = (pos.y() - imgRect.top()) / std::max(1.0, imgRect.height());
        const double w = std::clamp(rotVf.width(), 0.0, 1.0);
        const double h = std::clamp(rotVf.height(), 0.0, 1.0);
        const double left = std::clamp(fx - dragOffset_.x(), 0.0, 1.0 - w);
        const double top = std::clamp(fy - dragOffset_.y(), 0.0, 1.0 - h);
        const QPointF origCenter = unrotateNormPoint(QPointF(left + w * 0.5, top + h * 0.5), searchHitRotation_);
        onNavigateFraction(viewportPage_, origCenter);
    }

    int viewportPage_ = -1;
    int secondaryHighlightPage_ = -1;
    QRectF viewportRect_;
    bool draggingMarker_ = false;
    QPointF dragOffset_;
    QHash<int, QVector<QRectF>> searchHitsByPage_;
    int searchHitRotation_ = 0;
    QSet<int> filteredPages_;
    bool filterActive_ = false;
    bool updatingItemSizes_ = false;
    SearchTickScrollBar* searchScrollBar_ = nullptr;
};

void ThumbnailDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option,
                              const QModelIndex& index) const {
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setRenderHint(QPainter::SmoothPixmapTransform, true);

    const QPalette pal = option.palette;
    const bool selected = (option.state & QStyle::State_Selected) != 0;
    const bool secondary = list_ && !selected && (list_->secondaryHighlightPage() == index.row());
    const bool highlighted = selected || secondary;
    const bool hovered = (option.state & QStyle::State_MouseOver) != 0;
    const int rot = list_ ? list_->searchHitRotation() : 0;

    if (highlighted || hovered) {
        QColor bg = pal.color(QPalette::Highlight);
        bg.setAlpha(selected ? 45 : (secondary ? 30 : 22));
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
        if (rot == 0) {
            painter->drawImage(imgRect, thumb);
        } else {
            painter->save();
            painter->setClipRect(imgRect);
            painter->translate(QRectF(imgRect).center());
            painter->rotate(rot);
            const double dw = (rot == 90 || rot == 270) ? static_cast<double>(imgRect.height())
                                                        : static_cast<double>(imgRect.width());
            const double dh = (rot == 90 || rot == 270) ? static_cast<double>(imgRect.width())
                                                        : static_cast<double>(imgRect.height());
            painter->drawImage(QRectF(-dw * 0.5, -dh * 0.5, dw, dh), thumb);
            painter->restore();
        }
    }

    painter->setBrush(Qt::NoBrush);
    painter->setPen(QPen(pal.color(highlighted ? QPalette::Highlight : QPalette::Mid),
                         selected ? 1.5 : (secondary ? 1.3 : 1.0)));
    painter->drawRect(QRectF(imgRect).adjusted(0.5, 0.5, -0.5, -0.5));

    if (list_) {
        const QVector<QRectF> normHits = list_->searchHitsForPage(index.row());
        if (!normHits.isEmpty()) {
            painter->save();
            painter->setClipRect(imgRect);
            painter->setBrush(QColor(226, 33, 50, 28));
            painter->setPen(QPen(QColor(QStringLiteral("#e22132")), 1.5));
            for (const QRectF& nr : normHits) {
                const QRectF rn = rotateNormRect(nr, rot);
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

    if (list_ && !list_->hasActiveSearchOverlay() &&
        list_->viewportPage() == index.row() && !list_->viewportRect().isEmpty()) {
        const QRectF vf = rotateNormRect(list_->viewportRect(), rot);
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
    if (highlighted) font.setBold(true);
    painter->setFont(font);
    painter->setPen(pal.color(highlighted ? QPalette::Highlight : QPalette::Text));
    painter->drawText(labelRect, Qt::AlignHCenter | Qt::AlignVCenter,
                      index.data(Qt::DisplayRole).toString());

    painter->restore();
}

ReaderTab::ReaderTab(
    SceneService* service, int sidebarWidth, bool cpuDefault, bool darkTheme, bool docNight,
    QWidget* parent)
    : QWidget(parent)
    , service_(service)
    , darkTheme_(darkTheme)
    , docNight_(docNight)
    , thumbGenToken_(std::make_shared<std::atomic<int>>(0))
    , formGenToken_(std::make_shared<std::atomic<int>>(0))
    , searchGenToken_(std::make_shared<std::atomic<int>>(0))
    , annotSidebarGenToken_(std::make_shared<std::atomic<int>>(0)) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    modeStack_ = new QStackedWidget(this);
    readerPage_ = new QWidget(modeStack_);
    auto* readerLayout = new QVBoxLayout(readerPage_);
    readerLayout->setContentsMargins(0, 0, 0, 0);
    readerLayout->setSpacing(0);

    infoBanner_ = new QFrame(readerPage_);
    infoBanner_->setObjectName(QStringLiteral("editorModeBanner"));
    infoBanner_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    infoBanner_->setMaximumHeight(36);
    infoBanner_->setVisible(false);
    auto* infoLayout = new QHBoxLayout(infoBanner_);
    infoLayout->setContentsMargins(12, 4, 10, 4);
    infoLayout->setSpacing(8);
    infoBannerLabel_ = new QLabel(infoBanner_);
    infoBannerActionBtn_ = new QToolButton(infoBanner_);
    infoBannerActionBtn_->setText(trKo("편집 사용"));
    infoBannerActionBtn_->setVisible(false);
    infoBannerActionBtn_->setCursor(Qt::PointingHandCursor);
    connect(infoBannerActionBtn_, &QToolButton::clicked, this, &ReaderTab::unlockPdfAEditing);
    infoBannerToggleBtn_ = new QToolButton(infoBanner_);
    infoBannerToggleBtn_->setText(trKo("양식 강조"));
    infoBannerToggleBtn_->setCheckable(true);
    infoBannerToggleBtn_->setChecked(true);
    infoBannerToggleBtn_->setCursor(Qt::PointingHandCursor);
    infoBannerCloseBtn_ = new QToolButton(infoBanner_);
    infoBannerCloseBtn_->setText(trKo("닫기"));
    infoBannerCloseBtn_->setCursor(Qt::PointingHandCursor);
    infoLayout->addWidget(infoBannerLabel_, 1);
    infoLayout->addWidget(infoBannerActionBtn_);
    infoLayout->addWidget(infoBannerToggleBtn_);
    infoLayout->addWidget(infoBannerCloseBtn_);
    readerLayout->addWidget(infoBanner_, 0);

    splitter_ = new QSplitter(Qt::Horizontal, readerPage_);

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
    sidebarTitleBtn_->setToolTip(trKo("페이지 미리보기 / 책갈피 전환"));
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
    searchEdit_->setPlaceholderText(trKo("문서에서 찾기"));
    searchEdit_->setToolTip(trKo("검색어를 입력하면 바로 찾습니다"));
    searchEdit_->setClearButtonEnabled(true);
    searchEdit_->addAction(fluentIcon(QStringLiteral("search"), QColor(), 16), QLineEdit::LeadingPosition);
    searchLayout->addWidget(searchEdit_);

    auto* searchControls = new QHBoxLayout();
    searchControls->setContentsMargins(0, 0, 0, 0);
    searchControls->setSpacing(4);
    searchCountLabel_ = new QLabel(QString(), searchBar_);
    searchCountLabel_->setProperty("role", QStringLiteral("secondary"));
    searchThumbFilterBtn_ = new QToolButton(searchBar_);
    searchThumbFilterBtn_->setIcon(fluentIcon(QStringLiteral("thumbnails"), QColor(), 16));
    searchThumbFilterBtn_->setIconSize(QSize(16, 16));
    searchThumbFilterBtn_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    searchThumbFilterBtn_->setCheckable(true);
    searchThumbFilterBtn_->setChecked(true);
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
    searchTempOcrBtn_ = new QPushButton(trKo("임시 OCR 검색"), searchOcrBanner_);
    searchTempOcrBtn_->setToolTip(trKo("원본 PDF를 수정하지 않고 메모리에만 텍스트를 인식해 검색합니다"));
    searchTempOcrBtn_->setCursor(Qt::PointingHandCursor);
    searchOcrBtn_ = new QPushButton(trKo("문서 OCR..."), searchOcrBanner_);
    searchOcrBtn_->setCursor(Qt::PointingHandCursor);
    ocrBannerLayout->addWidget(searchOcrLabel_);
    auto* ocrBtnRow = new QHBoxLayout();
    ocrBtnRow->setContentsMargins(0, 0, 0, 0);
    ocrBtnRow->setSpacing(4);
    ocrBtnRow->addWidget(searchTempOcrBtn_);
    ocrBtnRow->addWidget(searchOcrBtn_);
    ocrBannerLayout->addLayout(ocrBtnRow);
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

    outlineTree_ = new OutlineTreeWidget(sidebarStack_);
    outlineTree_->onOrderDropped = [this]() { commitOutlineDragOrder(); };

    searchResultList_ = new QListWidget(sidebarStack_);
    searchResultList_->setObjectName(QStringLiteral("searchResultList"));

    annotSidebarWidget_ = new QWidget(sidebarStack_);
    annotSidebarWidget_->setObjectName(QStringLiteral("annotationSidebarPanel"));
    auto* asLayout = new QVBoxLayout(annotSidebarWidget_);
    asLayout->setContentsMargins(6, 6, 6, 6);
    asLayout->setSpacing(6);
    auto* asBtnRow = new QHBoxLayout();
    auto* asRefreshBtn = new QPushButton(trKo("새로 고침"), annotSidebarWidget_);
    auto* asExportBtn = new QPushButton(trKo("요약 내보내기..."), annotSidebarWidget_);
    asBtnRow->addWidget(asRefreshBtn);
    asBtnRow->addWidget(asExportBtn, 1);
    asLayout->addLayout(asBtnRow);
    annotSidebarList_ = new QListWidget(annotSidebarWidget_);
    annotSidebarList_->setObjectName(QStringLiteral("annotationSidebarList"));
    annotSidebarList_->setWordWrap(true);
    asLayout->addWidget(annotSidebarList_, 1);
    connect(asRefreshBtn, &QPushButton::clicked, this, [this]() { refreshAnnotationSidebar(); });
    connect(asExportBtn, &QPushButton::clicked, this, [this]() { exportAnnotationsSummary(); });
    connect(annotSidebarList_, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (!item) return;
        bool ok = false;
        const int pg = item->data(Qt::UserRole).toInt(&ok);
        const QRectF rect = item->data(Qt::UserRole + 1).toRectF();
        if (ok && pg >= 0) {
            goToPageWithHistory(pg);
            if (canvas_ && rect.isValid()) {
                canvas_->setActiveAnnotationHighlight(pg, rect);
            }
        }
    });

    sidebarStack_->addWidget(thumbs_);
    sidebarStack_->addWidget(pageList_);
    sidebarStack_->addWidget(outlineTree_);
    sidebarStack_->addWidget(searchResultList_);
    sidebarStack_->addWidget(annotSidebarWidget_);
    sidebarLayout->addWidget(sidebarStack_, 1);

    auto* rightPane = new QWidget(splitter_);
    auto* rightVBox = new QVBoxLayout(rightPane);
    rightVBox->setContentsMargins(0, 0, 0, 0);
    rightVBox->setSpacing(0);

    buildEpubBar(rightPane, rightVBox);

    splitViewSplitter_ = new QSplitter(Qt::Horizontal, rightPane);
    splitViewSplitter_->setObjectName(QStringLiteral("splitViewSplitter"));
    auto* canvasGridWidget = new QWidget(splitViewSplitter_);
    auto* grid = new QGridLayout(canvasGridWidget);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setSpacing(0);

    canvas_ = new Dx12Canvas(service, canvasGridWidget);
    canvas_->setCpuMode(cpuDefault);
    canvas_->setDarkTheme(darkTheme);
    canvas_->setDocumentNight(docNight);

    rulerCorner_ = new QLabel(QStringLiteral("mm"), canvasGridWidget);
    rulerCorner_->setFixedSize(22, 22);
    rulerCorner_->setAlignment(Qt::AlignCenter);
    rulerCorner_->setToolTip(trKo("단위: mm (실제 크기 Ctrl+1에서 모니터 1:1 실측)"));
    rulerCorner_->setVisible(false);

    hRuler_ = new CanvasRulerWidget(Qt::Horizontal, canvasGridWidget);
    hRuler_->setDarkTheme(darkTheme);
    hRuler_->setVisible(false);

    vRuler_ = new CanvasRulerWidget(Qt::Vertical, canvasGridWidget);
    vRuler_->setDarkTheme(darkTheme);
    vRuler_->setVisible(false);

    vScroll_ = new QScrollBar(Qt::Vertical, canvasGridWidget);
    hScroll_ = new QScrollBar(Qt::Horizontal, canvasGridWidget);
    grid->addWidget(rulerCorner_, 0, 0);
    grid->addWidget(hRuler_, 0, 1);
    grid->addWidget(vRuler_, 1, 0);
    grid->addWidget(canvas_, 1, 1);
    grid->addWidget(vScroll_, 1, 2);
    grid->addWidget(hScroll_, 2, 1);
    grid->setRowStretch(1, 1);
    grid->setColumnStretch(1, 1);
    splitViewSplitter_->addWidget(canvasGridWidget);
    rightVBox->addWidget(splitViewSplitter_, 1);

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
    readerLayout->addWidget(splitter_, 1);
    modeStack_->addWidget(readerPage_);
    modeStack_->setCurrentWidget(readerPage_);
    layout->addWidget(modeStack_, 1);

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
    connect(searchTempOcrBtn_, &QPushButton::clicked, this, [this]() {
        if (searchOcrProc_) {
            cancelInMemorySearchOcr();
        } else {
            startInMemorySearchOcr();
        }
    });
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
    connect(canvas_, &Dx12Canvas::annotRectDrawn, this, [this](int page, const QRectF& rr) {
        canvas_->setEditOverlayMode(Dx12Canvas::EditOverlayMode::None);
        const AnnotStyle st = SettingsStore().annotStyle(QStringLiteral("square"));
        const QColor c(st.color);
        QJsonObject op{
            {QStringLiteral("action"), QStringLiteral("annot_rect")},
            {QStringLiteral("page"), page},
            {QStringLiteral("rect"), QJsonArray{rr.left(), rr.top(), rr.right(), rr.bottom()}},
            {QStringLiteral("width"), st.width},
            {QStringLiteral("opacity"), st.opacity},
        };
        if (c.isValid()) op.insert(QStringLiteral("color"), QJsonArray{c.redF(), c.greenF(), c.blueF()});
        applyReaderAnnotationOp(op, trKo("사각형 주석을 추가했습니다 (Ctrl+S로 저장)."));
        if (sidebarMode_ == QStringLiteral("annotations")) refreshAnnotationSidebar();
    });
    connect(canvas_, &Dx12Canvas::annotArrowDrawn, this, [this](int page, const QPointF& a, const QPointF& b) {
        canvas_->setEditOverlayMode(Dx12Canvas::EditOverlayMode::None);
        const AnnotStyle st = SettingsStore().annotStyle(QStringLiteral("line"));
        const QColor c(st.color);
        QJsonObject op{
            {QStringLiteral("action"), QStringLiteral("annot_arrow")},
            {QStringLiteral("page"), page},
            {QStringLiteral("x0"), a.x()},
            {QStringLiteral("y0"), a.y()},
            {QStringLiteral("x1"), b.x()},
            {QStringLiteral("y1"), b.y()},
            {QStringLiteral("width"), st.width},
            {QStringLiteral("opacity"), st.opacity},
        };
        if (c.isValid()) op.insert(QStringLiteral("color"), QJsonArray{c.redF(), c.greenF(), c.blueF()});
        applyReaderAnnotationOp(op, trKo("화살표 주석을 추가했습니다 (Ctrl+S로 저장)."));
        if (sidebarMode_ == QStringLiteral("annotations")) refreshAnnotationSidebar();
    });
    connect(canvas_, &Dx12Canvas::annotInkDrawn, this, [this](int page, const QVector<QPointF>& pts) {
        QJsonArray stroke;
        for (const QPointF& pt : pts) {
            stroke.append(QJsonArray{pt.x(), pt.y()});
        }
        const AnnotStyle st = SettingsStore().annotStyle(QStringLiteral("ink"));
        const QColor c(st.color);
        QJsonObject op{
            {QStringLiteral("action"), QStringLiteral("annot_ink")},
            {QStringLiteral("page"), page},
            {QStringLiteral("strokes"), QJsonArray{stroke}},
            {QStringLiteral("width"), st.width},
            {QStringLiteral("opacity"), st.opacity},
        };
        if (c.isValid()) op.insert(QStringLiteral("color"), QJsonArray{c.redF(), c.greenF(), c.blueF()});
        applyReaderAnnotationOp(op, trKo("자유 필기 주석을 추가했습니다 (Ctrl+S로 저장)."));
        if (sidebarMode_ == QStringLiteral("annotations")) refreshAnnotationSidebar();
    });
    connect(canvas_, &Dx12Canvas::zoomChanged, this, [this](double) { syncRulers(); });
    connect(canvas_, &Dx12Canvas::pageChanged, this, [this](int) { syncRulers(); });
    connect(canvas_, &Dx12Canvas::viewRotationChanged, this, [this](int) { syncRulers(); });
    connect(canvas_, &Dx12Canvas::cursorViewportMoved, this, [this](const QPointF& pos) {
        if (!rulersVisible_ || !hRuler_ || !vRuler_) return;
        hRuler_->setCursorPos(pos.x());
        vRuler_->setCursorPos(pos.y());
    });
    epubResizeTimer_.setSingleShot(true);
    epubResizeTimer_.setInterval(300);
    connect(&epubResizeTimer_, &QTimer::timeout, this, [this]() {
        if (isEpub_ && epubAutoReflow_ && !epubRelayouting_ && canvas_ && canvas_->hasDocument()) {
            float nw = 520.0f;
            float nh = 740.0f;
            computeEpubPageSize(nw, nh);
            if (std::abs(nw - epubLayout_.width) >= 24.0f || std::abs(nh - epubLayout_.height) >= 36.0f) {
                applyEpubRelayout(false);
            }
        }
    });
    connect(canvas_, &Dx12Canvas::viewportResized, this, [this]() {
        if (isEpub_ && epubAutoReflow_ && !presentationHidden_) {
            epubResizeTimer_.start();
        }
    });
    connect(vScroll_, &QScrollBar::valueChanged, this, [this](int val) {
        canvas_->setScrollY(static_cast<double>(val));
    });
    connect(hScroll_, &QScrollBar::valueChanged, this, [this](int val) {
        canvas_->setScrollX(static_cast<double>(val));
    });

    connect(thumbs_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row < 0 || row >= canvas_->pageCount()) return;
        if (!searchHits_.isEmpty()) {
            for (int i = 0; i < searchHits_.size(); ++i) {
                if (searchHits_[i].pageIndex == row) {
                    currentHitIndex_ = i;
                    updateSearchCountLabel();
                    recordHistory(row);
                    canvas_->scrollToSearchHit(i);
                    emit tabUpdated();
                    return;
                }
            }
        }
        if (row != canvas_->currentPage()) {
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
    connect(outlineTree_, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* item, int col) {
        if (populatingOutline_ || !item || col != 0 || item->isDisabled()) return;
        if (!item->data(0, Qt::UserRole + 1).isValid()) return;
        const QString prevTitle = item->data(0, Qt::UserRole + 3).toString();
        const QString nextTitle = item->text(0).trimmed();
        if (nextTitle.isEmpty() || nextTitle == prevTitle) {
            populatingOutline_ = true;
            item->setText(0, prevTitle);
            populatingOutline_ = false;
            return;
        }
        const int idx = item->data(0, Qt::UserRole + 1).toInt();
        item->setData(0, Qt::UserRole + 3, nextTitle);
        QJsonArray ops;
        ops.append(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("rename_bookmark")},
            {QStringLiteral("index"), idx},
            {QStringLiteral("title"), nextTitle},
        });
        applyInPlaceEdit(ops, trKo("책갈피 이름을 변경했습니다."), false);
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
                emit canvas_->statusMessage(trKo("지원하지 않거나 안전하지 않은 링크 형식입니다."));
            }
        }
    });
    connect(canvas_, &Dx12Canvas::navigateBackRequested, this, [this]() { navigateHistory(true); });
    connect(canvas_, &Dx12Canvas::navigateForwardRequested, this, [this]() { navigateHistory(false); });
    connect(canvas_, &Dx12Canvas::notePlaceRequested, this, [this](int pageIndex, const QPointF& pagePt) {
        bool ok = false;
        const QString text = QInputDialog::getMultiLineText(
            this, trKo("메모 추가"), trKo("메모 내용"), QString(), &ok);
        if (!ok || text.trimmed().isEmpty()) return;
        const AnnotStyle st = SettingsStore().annotStyle(QStringLiteral("note"));
        const QColor c(st.color);
        QJsonObject op{
            {QStringLiteral("action"), QStringLiteral("note")},
            {QStringLiteral("page"), pageIndex},
            {QStringLiteral("x"), pagePt.x()},
            {QStringLiteral("y"), pagePt.y()},
            {QStringLiteral("text"), text},
            {QStringLiteral("opacity"), st.opacity},
        };
        if (c.isValid()) op.insert(QStringLiteral("color"), QJsonArray{c.redF(), c.greenF(), c.blueF()});
        applyReaderAnnotationOp(op, trKo("메모를 추가했습니다 (Ctrl+S로 저장)."));
    });
    connect(canvas_, &Dx12Canvas::annotSelectionChanged, this, [this](bool selected, const PdfAnnot& annot) {
        emit annotSelectionChanged(selected, annot);
    });
    connect(canvas_, &Dx12Canvas::highlightSelectionRequested, this, &ReaderTab::highlightSelection);
    connect(canvas_, &Dx12Canvas::highlightWithNoteRequested, this, &ReaderTab::highlightSelectionWithNote);
    connect(canvas_, &Dx12Canvas::underlineSelectionRequested, this, &ReaderTab::underlineSelection);
    connect(canvas_, &Dx12Canvas::strikeoutSelectionRequested, this, &ReaderTab::strikeoutSelection);
    connect(canvas_, &Dx12Canvas::quickNoteAtRequested, this, &ReaderTab::addQuickNoteAt);
    connect(canvas_, &Dx12Canvas::annotDrawModeRequested, this, &ReaderTab::startAnnotDrawMode);
    connect(canvas_, &Dx12Canvas::addBookmarkRequested, this, &ReaderTab::addBookmarkAtCurrentPage);
    connect(canvas_, &Dx12Canvas::noteAnnotClicked, this, &ReaderTab::editCanvasAnnotation);
    connect(canvas_, &Dx12Canvas::annotEditRequested, this, &ReaderTab::editCanvasAnnotation);
    connect(canvas_, &Dx12Canvas::annotDeleteRequested, this, &ReaderTab::deleteCanvasAnnotation);
    connect(canvas_, &Dx12Canvas::exitPresentationRequested, this, &ReaderTab::exitPresentationRequested);
    connect(infoBannerToggleBtn_, &QToolButton::toggled, this, [this](bool on) {
        if (canvas_) canvas_->setFormHighlightEnabled(on);
    });
    connect(infoBannerCloseBtn_, &QToolButton::clicked, this, [this]() {
        if (canvas_ && canvas_->editOverlayMode() == Dx12Canvas::EditOverlayMode::PlaceStamp) {
            hasPendingStamp_ = false;
            canvas_->clearStampPreview();
            canvas_->setEditOverlayMode(Dx12Canvas::EditOverlayMode::None);
        } else if (canvas_ && (canvas_->editOverlayMode() == Dx12Canvas::EditOverlayMode::DrawAnnotRect ||
                               canvas_->editOverlayMode() == Dx12Canvas::EditOverlayMode::DrawAnnotArrow ||
                               canvas_->editOverlayMode() == Dx12Canvas::EditOverlayMode::DrawAnnotInk)) {
            canvas_->setEditOverlayMode(Dx12Canvas::EditOverlayMode::None);
            emit canvas_->statusMessage(trKo("주석 그리기 모드를 종료했습니다."));
        } else if (isPdfAProtected() && !pdfaBannerDismissed_) {
            pdfaBannerDismissed_ = true;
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
        applyInPlaceEdit(ops, trKo("서명/도장을 삽입했습니다."));
    });
    connect(canvas_, &Dx12Canvas::formWidgetClicked, this, [this](const PdfFormWidget& widget, const QRect& globalRect) {
        if (embeddedInEditor_ || widget.readonly) return;
        if (isPdfAProtected()) {
            emit canvas_->statusMessage(
                trKo("%1 문서는 읽기 전용으로 보호되어 있습니다. 상단 배너에서 '편집 사용'을 눌러 잠금을 해제하세요.")
                    .arg(pdfaLabel_));
            return;
        }
        if (!formEditable_) return;
        if (widget.type == QLatin1String("checkbox")) {
            QJsonArray ops;
            ops.append(QJsonObject{
                {QStringLiteral("action"), QStringLiteral("set_form_field")},
                {QStringLiteral("page"), widget.pageIndex},
                {QStringLiteral("xref"), widget.xref},
                {QStringLiteral("name"), widget.name},
                {QStringLiteral("toggle"), true},
            });
            applyInPlaceEdit(ops, trKo("양식 항목을 저장했습니다."));
        } else if (widget.type == QLatin1String("radio")) {
            QJsonArray ops;
            ops.append(QJsonObject{
                {QStringLiteral("action"), QStringLiteral("set_form_field")},
                {QStringLiteral("page"), widget.pageIndex},
                {QStringLiteral("xref"), widget.xref},
                {QStringLiteral("name"), widget.name},
                {QStringLiteral("checked"), true},
            });
            applyInPlaceEdit(ops, trKo("양식 선택을 저장했습니다."));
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
            applyInPlaceEdit(ops, trKo("서명을 삽입했습니다."));
        } else if (widget.type == QLatin1String("text") ||
                   widget.type == QLatin1String("combobox") ||
                   widget.type == QLatin1String("listbox")) {
            showFormFieldPopup(
                this, widget, globalRect, canvas_ && canvas_->isDarkTheme(),
                [this](const QJsonObject& op) {
                    QJsonArray ops;
                    ops.append(op);
                    applyInPlaceEdit(ops, trKo("양식 입력을 저장했습니다."));
                });
        }
    });

    connect(canvas_, &Dx12Canvas::viewRotationChanged, this, [this](int) {
        syncSearchHitRotation();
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
        syncThumbnailHighlight();
        syncOutlineToPage(page);
        requestVisibleThumbnails();
        emit tabUpdated();
    });
    connect(canvas_, &Dx12Canvas::diagnosticsChanged, this, [this]() {
        syncThumbnailHighlight();
        emit tabUpdated();
    });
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
    thumbs_->onSearchHitClicked = [this](int page, int hitIdxInPage) {
        QVector<int> pageHitIndices;
        for (int i = 0; i < searchHits_.size(); ++i) {
            if (searchHits_[i].pageIndex == page) {
                pageHitIndices.append(i);
            }
        }
        if (pageHitIndices.isEmpty()) return;
        const int clamped = std::clamp(hitIdxInPage, 0, static_cast<int>(pageHitIndices.size()) - 1);
        currentHitIndex_ = pageHitIndices[clamped];
        updateSearchCountLabel();
        recordHistory(page);
        canvas_->scrollToSearchHit(currentHitIndex_);
        emit tabUpdated();
    };
}

ReaderTab::~ReaderTab() {
    ++thumbGen_;
    if (thumbGenToken_) {
        thumbGenToken_->store(thumbGen_, std::memory_order_relaxed);
    }
    ++outlineGen_;
    ++searchGen_;
    if (searchGenToken_) {
        searchGenToken_->store(searchGen_, std::memory_order_relaxed);
    }
    if (annotManager_) {
        annotManager_->close();
        delete annotManager_;
    }
    cancelInMemorySearchOcr();
    if (rhwpProcess_ && rhwpProcess_->state() != QProcess::NotRunning) {
        rhwpProcess_->kill();
        rhwpProcess_->waitForFinished(1500);
    }
    if (isEpub_ && !displayPath_.isEmpty()) {
        PdfBridge::instance().evictDocument(displayPath_);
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
    pdfaLabel_.clear();
    editRestrictionReason_.clear();
    pdfaUnlocked_ = false;
    pdfaBannerDismissed_ = false;
    formWidgets_.clear();
    const bool isHwp = path.endsWith(QStringLiteral(".hwp"), Qt::CaseInsensitive);
    const bool isHwpx = path.endsWith(QStringLiteral(".hwpx"), Qt::CaseInsensitive);
    isEpub_ = path.endsWith(QStringLiteral(".epub"), Qt::CaseInsensitive);
    isHwpx_ = isHwp || isHwpx;
    hancomLabel_ = isHwp ? QStringLiteral("HWP")
                         : (isHwpx ? QStringLiteral("HWPX")
                                   : (isEpub_ ? QStringLiteral("EPUB") : QString()));
    if (epubBar_) epubBar_->setVisible(isEpub_ && !presentationHidden_);
    if (isEpub_) {
        SettingsStore st;
        epubLayout_.enabled = true;
        epubLayout_.fontSize = static_cast<float>(st.epubFontSize());
        epubLayout_.marginPt = st.epubMarginPt();
        epubLayout_.theme = st.epubTheme();
        epubAutoReflow_ = st.epubAutoReflow();
        computeEpubPageSize(epubLayout_.width, epubLayout_.height);
        syncEpubBarControls();
        applyEpubBarTheme(darkTheme_);
        const QString css = buildEpubUserCss(epubLayout_, effectiveEpubDarkTheme());
        PdfBridge::instance().setEpubLayout(path, epubLayout_.width, epubLayout_.height, epubLayout_.fontSize, css);
        if (canvas_) canvas_->setEpubNativeThemeActive(true);
        if (secondaryCanvas_) secondaryCanvas_->setEpubNativeThemeActive(true);
    } else {
        epubLayout_.enabled = false;
        if (canvas_) canvas_->setEpubNativeThemeActive(false);
        if (secondaryCanvas_) secondaryCanvas_->setEpubNativeThemeActive(false);
    }
    if (!hwpxTimerWired_) {
        hwpxTimerWired_ = true;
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
    }
    if (!hwpxWatcher_) {
        hwpxWatcher_ = new QFileSystemWatcher(this);
        connect(hwpxWatcher_, &QFileSystemWatcher::fileChanged, this, [this](const QString&) {
            if (isHwpx_) hwpxReloadTimer_.start();
        });
    } else if (!hwpxWatcher_->files().isEmpty()) {
        hwpxWatcher_->removePaths(hwpxWatcher_->files());
    }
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
    if (!pos.valid) return;
    if (isHwpx_ && (!canvas_ || !canvas_->hasDocument())) {
        hwpxSavedView_ = pos;
        return;
    }
    if (!canvas_ || !canvas_->hasDocument()) return;
    canvas_->applyViewState(pos.page, pos.zoom, pos.scrollX, pos.scrollY, pos.twoPage, pos.rotation);
    syncThumbnailHighlight();
    syncSearchHitRotation();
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
                if (errorOut) *errorOut = trKo("암호가 올바르지 않습니다.");
                return false;
            }
            info = PdfBridge::instance().inspect(pdfPath);
        } else {
            QString prompt = trKo("이 문서는 암호로 보호되어 있습니다.\n암호를 입력하세요:");
            while (true) {
                bool accepted = false;
                const QString pw = QInputDialog::getText(
                    this,
                    trKo("PDF 암호 입력"),
                    prompt,
                    QLineEdit::Password,
                    QString(),
                    &accepted);
                if (!accepted) {
                    if (errorOut) *errorOut = trKo("암호 입력이 취소되었습니다.");
                    return false;
                }
                if (PdfBridge::instance().authenticate(pdfPath, pw)) {
                    info = PdfBridge::instance().inspect(pdfPath);
                    break;
                }
                prompt = trKo("암호가 올바르지 않습니다.\n다시 입력하세요:");
            }
        }
    }
    if (!info.ok) {
        if (errorOut) *errorOut = info.error;
        return false;
    }
    preparing_ = false;
    cancelInMemorySearchOcr();
    inMemoryOcrByPage_.clear();
    renderPdfPath_ = pdfPath;
    navHistory_ = {0};
    navHistoryIdx_ = 0;
    canvas_->setDocument(renderPdfPath_, info);
    if (secondaryCanvas_ && splitMode_ != SplitMode::None) {
        secondaryCanvas_->setDocument(renderPdfPath_, info);
    }
    populateThumbnails();
    startOutlineLoad();
    if (!isEpub_) {
        startFormWidgetLoad();
    }
    if (!isHwpx_ && !isEpub_ && !displayPath_.isEmpty() && pdfPath == displayPath_) {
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
    cancelInMemorySearchOcr();
    inMemoryOcrByPage_.clear();
    renderPdfPath_ = pdfPath;
    if (samePageCount && canvas_->hasDocument()) {
        canvas_->updateDocumentInPlace(renderPdfPath_, info, editedPage);
    } else {
        canvas_->setDocument(renderPdfPath_, info);
    }
    if (secondaryCanvas_ && splitMode_ != SplitMode::None) {
        if (samePageCount && secondaryCanvas_->hasDocument() &&
            secondaryCanvas_->pageCount() == info.pageCount) {
            secondaryCanvas_->updateDocumentInPlace(renderPdfPath_, info, editedPage);
        } else {
            const ReadingPosition secPos{
                secondaryCanvas_->currentPage(),
                secondaryCanvas_->zoom(),
                secondaryCanvas_->scrollX(),
                secondaryCanvas_->scrollY(),
                secondaryCanvas_->isTwoPageMode(),
                secondaryCanvas_->viewRotation(),
                true,
            };
            secondaryCanvas_->setDocument(renderPdfPath_, info);
            secondaryCanvas_->applyViewState(
                std::clamp(secPos.page, 0, std::max(0, info.pageCount - 1)),
                secPos.zoom, secPos.scrollX, secPos.scrollY, secPos.twoPage, secPos.rotation);
        }
    }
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
            *errorOut = trKo("%1 문서 변환기를 찾을 수 없습니다.").arg(label);
        }
        return false;
    }

    auto nextDir = std::make_shared<QTemporaryDir>(QDir::tempPath() + QStringLiteral("/leaflet-qt-hwpx-XXXXXX"));
    if (!nextDir->isValid()) {
        if (errorOut) *errorOut = trKo("임시 폴더를 만들 수 없습니다.");
        return false;
    }

    if (rhwpProcess_) {
        QProcess* oldProc = rhwpProcess_;
        rhwpProcess_ = nullptr;
        oldProc->disconnect(this);
        if (oldProc->state() != QProcess::NotRunning) {
            oldProc->kill();
            oldProc->waitForFinished(1000);
        }
        oldProc->deleteLater();
    }

    const QString outPdf = QDir(nextDir->path()).filePath(QStringLiteral("preview.pdf"));
    preparing_ = true;

    auto* proc = new QProcess(this);
    rhwpProcess_ = proc;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("RHWP_WEBFONT_OFFLINE"), QStringLiteral("1"));
    proc->setProcessEnvironment(env);
    connect(proc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, [this, proc, nextDir, outPdf, label](int exitCode, QProcess::ExitStatus status) {
        if (rhwpProcess_ == proc) {
            rhwpProcess_ = nullptr;
        }
        preparing_ = false;
        if (status != QProcess::NormalExit || exitCode != 0 || !QFileInfo::exists(outPdf)) {
            const QString err = QString::fromUtf8(proc->readAllStandardError()).trimmed();
            proc->deleteLater();
            emit openFailed(err.isEmpty() ? trKo("%1 미리보기를 변환하지 못했습니다.").arg(label) : err);
            emit tabUpdated();
            return;
        }
        proc->deleteLater();
        auto prevDir = hwpxTempDir_;
        hwpxTempDir_ = nextDir;
        QString err;
        if (!openPdfInternal(outPdf, &err)) {
            hwpxTempDir_ = prevDir;
            emit openFailed(err.isEmpty() ? trKo("변환된 %1 문서를 열지 못했습니다.").arg(label) : err);
            emit tabUpdated();
        } else if (hwpxSavedView_.valid) {
            applyViewState(hwpxSavedView_);
            hwpxSavedView_.valid = false;
        }
    });
    connect(proc, &QProcess::errorOccurred, this, [this, proc, label](QProcess::ProcessError err) {
        if (err == QProcess::FailedToStart) {
            if (rhwpProcess_ == proc) {
                rhwpProcess_ = nullptr;
            }
            preparing_ = false;
            proc->deleteLater();
            emit openFailed(trKo("%1 변환기 실행에 실패했습니다.").arg(label));
            emit tabUpdated();
        }
    });

    proc->start(rhwp, {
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
    thumbLruOrder_.clear();
    thumbCacheBytes_ = 0;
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
            pageList_->addItem(trKo("%1 페이지").arg(i + 1));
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
    thumbs_->setViewRotation(canvas_->viewRotation());
    thumbs_->updateItemSizes();
    thumbs_->syncScrollBarTicks();
    syncThumbnailHighlight();
    thumbs_->blockSignals(false);
    requestVisibleThumbnails();
}

void ReaderTab::syncThumbnailHighlight() {
    if (!thumbs_ || !canvas_) return;
    int companion = -1;
    if (canvas_->isTwoPageMode() && canvas_->pageCount() > 1) {
        const int cur = canvas_->currentPage();
        const int rowStart = cur - (cur % 2);
        const int cand = (cur == rowStart) ? (rowStart + 1) : rowStart;
        if (cand >= 0 && cand < canvas_->pageCount()) {
            companion = cand;
        }
    }
    thumbs_->setSecondaryHighlightPage(companion);
}

void ReaderTab::requestVisibleThumbnails() {
    const int n = canvas_->pageCount();
    if (n <= 0 || renderPdfPath_.isEmpty() || !isVisible() ||
        !sidebarContainer_->isVisible() || sidebarStack_->currentWidget() != thumbs_) {
        return;
    }

    QVector<int> rowsToRequest;
    QVector<int> visibleRows;
    for (int row = 0; row < n; ++row) {
        if (!thumbs_->isRowHidden(row)) {
            visibleRows.append(row);
        }
    }
    if (visibleRows.isEmpty()) return;

    int firstPos = 0;
    int lastPos = std::min(static_cast<int>(visibleRows.size()) - 1, 12);
    if (thumbs_->isVisible() && thumbs_->viewport()->height() > 0) {
        const QRect vp = thumbs_->viewport()->rect();
        int firstVis = -1;
        int lastVis = -1;
        for (int idx = 0; idx < visibleRows.size(); ++idx) {
            const int row = visibleRows[idx];
            if (QListWidgetItem* it = thumbs_->item(row)) {
                if (thumbs_->visualItemRect(it).intersects(vp)) {
                    if (firstVis < 0) firstVis = idx;
                    lastVis = idx;
                } else if (firstVis >= 0) {
                    break;
                }
            }
        }
        if (firstVis >= 0) {
            firstPos = std::max(0, firstVis - 6);
            lastPos = std::min(static_cast<int>(visibleRows.size()) - 1, lastVis + 8);
        } else {
            const int curIdx = visibleRows.indexOf(canvas_->currentPage());
            if (curIdx >= 0) {
                firstPos = std::max(0, curIdx - 4);
                lastPos = std::min(static_cast<int>(visibleRows.size()) - 1, curIdx + 8);
            }
        }
    }
    rowsToRequest.reserve(lastPos - firstPos + 1);
    for (int idx = firstPos; idx <= lastPos; ++idx) {
        rowsToRequest.append(visibleRows[idx]);
    }

    const int maxDim = std::clamp(
        qRound(std::max(120, thumbs_->viewport()->width()) * devicePixelRatioF()), 240, 640);
    for (int i : rowsToRequest) {
        if (!requestedThumbs_.contains(i)) {
            requestedThumbs_.insert(i);
            QPointer<ReaderTab> tab(this);
            auto token = thumbGenToken_;
            const int gen = thumbGen_;
            RasterWorkerPool::instance().enqueueRenderBgra(
                2,
                trKo("썸네일 · p.%1").arg(i + 1),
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
        const QImage prevImg = item->data(Qt::UserRole).value<QImage>();
        if (!prevImg.isNull()) {
            thumbCacheBytes_ = std::max<qint64>(0, thumbCacheBytes_ - prevImg.sizeInBytes());
        }
        item->setData(Qt::UserRole, image);
        thumbCacheBytes_ += image.sizeInBytes();
        thumbLruOrder_.removeAll(page);
        thumbLruOrder_.append(page);

        if (thumbCacheBytes_ > kMaxThumbCacheBytes) {
            const QRect vp = thumbs_->viewport() ? thumbs_->viewport()->rect() : QRect();
            int i = 0;
            while (thumbCacheBytes_ > kMaxThumbCacheBytes && i < thumbLruOrder_.size() - 1) {
                const int cand = thumbLruOrder_[i];
                QListWidgetItem* cit = thumbs_->item(cand);
                if (!cit) {
                    thumbLruOrder_.removeAt(i);
                    continue;
                }
                if (!vp.isEmpty() && thumbs_->visualItemRect(cit).intersects(vp)) {
                    ++i;
                    continue;
                }
                const QImage oldImg = cit->data(Qt::UserRole).value<QImage>();
                if (!oldImg.isNull()) {
                    thumbCacheBytes_ = std::max<qint64>(0, thumbCacheBytes_ - oldImg.sizeInBytes());
                }
                cit->setData(Qt::UserRole, QVariant());
                requestedThumbs_.remove(cand);
                thumbLruOrder_.removeAt(i);
            }
        }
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
    QVector<PdfOutlineItem> merged = items;
    if (isEpub_ && !displayPath_.isEmpty()) {
        const QVector<PdfOutlineItem> userBm = SettingsStore().epubBookmarks(displayPath_);
        const int maxPg = canvas_ ? std::max(0, canvas_->pageCount() - 1) : 0;
        for (PdfOutlineItem bm : userBm) {
            bm.page = std::clamp(bm.page, 0, maxPg);
            bm.level = 1;
            merged.append(bm);
        }
    }
    populatingOutline_ = true;
    outlineTree_->clear();
    if (merged.isEmpty()) {
        auto* empty = new QTreeWidgetItem(outlineTree_);
        empty->setText(0, trKo("(목차 없음)"));
        empty->setData(0, Qt::UserRole, -1);
        empty->setDisabled(true);
        outlineTree_->setReorderEnabled(false);
        populatingOutline_ = false;
        return;
    }

    std::stack<std::pair<int, QTreeWidgetItem*>> parents;
    int flatIndex = 0;
    for (const PdfOutlineItem& item : merged) {
        while (!parents.empty() && parents.top().first >= item.level) {
            parents.pop();
        }
        QTreeWidgetItem* node = parents.empty()
                                    ? new QTreeWidgetItem(outlineTree_)
                                    : new QTreeWidgetItem(parents.top().second);
        const QString title = item.title.isEmpty() ? trKo("(제목 없음)") : item.title;
        node->setText(0, title);
        node->setData(0, Qt::UserRole, item.page);
        node->setData(0, Qt::UserRole + 1, flatIndex);
        node->setData(0, Qt::UserRole + 2, item.level);
        node->setData(0, Qt::UserRole + 3, title);
        if (item.page >= 0) {
            node->setToolTip(0, trKo("%1쪽").arg(item.page + 1));
        }
        parents.push({item.level, node});
        ++flatIndex;
    }
    outlineTree_->expandToDepth(0);
    populatingOutline_ = false;
    updateOutlineEditability();
    syncOutlineToPage(canvas_ ? canvas_->currentPage() : 0);
}

void ReaderTab::updateOutlineEditability() {
    if (!outlineTree_) return;
    const bool ro = QCoreApplication::arguments().contains(QStringLiteral("--read-only"));
    const bool editable = !isHwpx_ && !isEpub_ && !isPdfAProtected() && editRestrictionReason_.isEmpty() && !ro;
    outlineTree_->setReorderEnabled(editable);
    populatingOutline_ = true;
    std::function<void(QTreeWidgetItem*)> applyFlags = [&](QTreeWidgetItem* node) {
        if (!node) return;
        if (!node->isDisabled() && node->data(0, Qt::UserRole + 1).isValid()) {
            Qt::ItemFlags f = node->flags();
            if (editable) {
                f |= Qt::ItemIsEditable | Qt::ItemIsDragEnabled | Qt::ItemIsDropEnabled;
            } else {
                f &= ~(Qt::ItemIsEditable | Qt::ItemIsDragEnabled | Qt::ItemIsDropEnabled);
            }
            node->setFlags(f);
        }
        for (int c = 0; c < node->childCount(); ++c) {
            applyFlags(node->child(c));
        }
    };
    for (int i = 0; i < outlineTree_->topLevelItemCount(); ++i) {
        applyFlags(outlineTree_->topLevelItem(i));
    }
    populatingOutline_ = false;
}

void ReaderTab::syncOutlineToPage(int page) {
    if (!outlineTree_ || outlineTree_->topLevelItemCount() == 0) return;
    QTreeWidgetItem* best = nullptr;
    std::function<void(QTreeWidgetItem*)> walk = [&](QTreeWidgetItem* node) {
        if (!node || node->isDisabled() || !node->data(0, Qt::UserRole + 1).isValid()) return;
        bool okPage = false;
        const int ip = node->data(0, Qt::UserRole).toInt(&okPage);
        if (okPage && ip >= 0 && ip <= page) {
            best = node;
        }
        for (int c = 0; c < node->childCount(); ++c) {
            walk(node->child(c));
        }
    };
    for (int i = 0; i < outlineTree_->topLevelItemCount(); ++i) {
        walk(outlineTree_->topLevelItem(i));
    }
    if (best && outlineTree_->currentItem() != best) {
        const QSignalBlocker blocker(outlineTree_);
        for (QTreeWidgetItem* anc = best->parent(); anc; anc = anc->parent()) {
            anc->setExpanded(true);
        }
        outlineTree_->setCurrentItem(best);
        if (outlineTree_->isVisible()) {
            outlineTree_->scrollToItem(best, QAbstractItemView::EnsureVisible);
        }
    }
}

void ReaderTab::commitOutlineDragOrder() {
    if (!outlineTree_ || populatingOutline_) return;
    QJsonArray order;
    std::function<void(QTreeWidgetItem*, int)> collect = [&](QTreeWidgetItem* node, int depth) {
        if (!node || node->isDisabled() || !node->data(0, Qt::UserRole + 1).isValid()) return;
        order.append(QJsonArray{depth, node->data(0, Qt::UserRole + 1).toInt()});
        for (int c = 0; c < node->childCount(); ++c) {
            collect(node->child(c), depth + 1);
        }
    };
    for (int i = 0; i < outlineTree_->topLevelItemCount(); ++i) {
        collect(outlineTree_->topLevelItem(i), 1);
    }
    if (order.isEmpty()) return;
    QJsonArray ops;
    ops.append(QJsonObject{
        {QStringLiteral("action"), QStringLiteral("reorder_bookmarks")},
        {QStringLiteral("order"), order},
    });
    applyInPlaceEdit(ops, trKo("책갈피 순서를 변경했습니다."), false);
}

static QString annotKindDisplayName(const QString& type) {
    if (type == QLatin1String("highlight")) return trKo("하이라이트");
    if (type == QLatin1String("note")) return trKo("메모");
    if (type == QLatin1String("underline")) return trKo("밑줄");
    if (type == QLatin1String("strikeout")) return trKo("취소선");
    if (type == QLatin1String("squiggly")) return trKo("물결 밑줄");
    if (type == QLatin1String("freetext")) return trKo("텍스트");
    if (type == QLatin1String("square")) return trKo("사각형");
    if (type == QLatin1String("circle")) return trKo("원형");
    if (type == QLatin1String("line")) return trKo("화살표 / 선");
    if (type == QLatin1String("ink")) return trKo("자유 필기");
    return type.isEmpty() ? trKo("주석") : type;
}

void ReaderTab::editCanvasAnnotation(const PdfAnnot& annot) {
    if (annot.xref <= 0) return;
    const bool ro = QCoreApplication::arguments().contains(QStringLiteral("--read-only"));
    const bool editable = !isHwpx_ && !isEpub_ && !isPdfAProtected() && editRestrictionReason_.isEmpty() && !ro;
    if (!editable) {
        QString body = annot.contents.trimmed();
        if (body.isEmpty()) body = trKo("(내용 없음)");
        if (!annot.author.trimmed().isEmpty()) {
            body = annot.author.trimmed() + QStringLiteral("\n\n") + body;
        }
        QMessageBox::information(this, trKo("메모 보기"), body);
        return;
    }
    bool ok = false;
    const QString next = QInputDialog::getMultiLineText(
        this, trKo("메모 편집"), trKo("메모 내용"), annot.contents, &ok);
    if (!ok || next == annot.contents) return;
    QJsonObject op{
        {QStringLiteral("action"), QStringLiteral("edit_note")},
        {QStringLiteral("page"), annot.pageIndex},
        {QStringLiteral("xref"), annot.xref},
        {QStringLiteral("nm"), annot.nm},
        {QStringLiteral("annot_type"), annot.type},
        {QStringLiteral("rect"), QJsonArray{annot.rect.left(), annot.rect.top(),
                                            annot.rect.right(), annot.rect.bottom()}},
        {QStringLiteral("text"), next},
    };
    if (applyReaderAnnotationOp(op, trKo("메모를 수정했습니다 (Ctrl+S로 저장)."))) {
        if (sidebarMode_ == QStringLiteral("annotations")) refreshAnnotationSidebar();
    }
}

void ReaderTab::deleteCanvasAnnotation(const PdfAnnot& annot) {
    if (annot.xref <= 0) return;
    const bool ro = QCoreApplication::arguments().contains(QStringLiteral("--read-only"));
    const bool editable = !isHwpx_ && !isEpub_ && !isPdfAProtected() && editRestrictionReason_.isEmpty() && !ro;
    if (!editable) {
        if (canvas_) emit canvas_->statusMessage(trKo("읽기 전용 문서에서는 주석을 삭제할 수 없습니다."));
        return;
    }
    if (QMessageBox::question(
            this, trKo("주석 삭제"),
            trKo("선택한 주석(%1)을 삭제할까요?").arg(annotKindDisplayName(annot.type))) != QMessageBox::Yes) {
        return;
    }
    QJsonObject op{
        {QStringLiteral("action"), QStringLiteral("delete_annot")},
        {QStringLiteral("page"), annot.pageIndex},
        {QStringLiteral("xref"), annot.xref},
        {QStringLiteral("nm"), annot.nm},
        {QStringLiteral("annot_type"), annot.type},
        {QStringLiteral("rect"), QJsonArray{annot.rect.left(), annot.rect.top(),
                                            annot.rect.right(), annot.rect.bottom()}},
    };
    if (applyReaderAnnotationOp(op, trKo("주석을 삭제했습니다 (Ctrl+S로 저장)."))) {
        if (sidebarMode_ == QStringLiteral("annotations")) refreshAnnotationSidebar();
    }
}

bool ReaderTab::applyInPlaceEdit(
    const QJsonArray& ops, const QString& successStatus, bool reloadDocument) {
    if (displayPath_.isEmpty() || ops.isEmpty()) return false;
    if (isHwpx_ || isEpub_) {
        QMessageBox::information(this, QStringLiteral("Leaflet"),
                                 isEpub_ ? trKo("EPUB 문서는 주석이나 PDF 개체를 직접 저장할 수 없습니다.")
                                         : trKo("한글 문서는 주석이나 책갈피를 직접 저장할 수 없습니다."));
        return false;
    }
    if (!editRestrictionReason_.isEmpty()) {
        QMessageBox::warning(this, trKo("편집할 수 없는 문서"), editRestrictionReason_);
        return false;
    }

    const ReadingPosition savedPos = captureViewState();
    QJsonObject reply;
    QString err;
    const QJsonObject req{
        {QStringLiteral("source"), displayPath_},
        {QStringLiteral("in_place"), true},
        {QStringLiteral("operations"), ops},
    };
    if (!runEditorWorkerSync(this, req, &reply, &err, 30000)) {
        QMessageBox::warning(this, QStringLiteral("Leaflet"),
                             err.isEmpty() ? trKo("문서 저장에 실패했습니다.") : err);
        return false;
    }

    if (!annotWorkingPdf_.isEmpty()) {
        reloadFromDiskPreservingView();
    } else if (reloadDocument) {
        QString reloadErr;
        if (openPdfInternal(displayPath_, &reloadErr)) {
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
    if (!canvas_ || !canvas_->hasDocument() || isEpub_) return;
    const int page = canvas_->selectionPage();
    const QVector<QRectF> rects = canvas_->selectionRects();
    if (page < 0 || rects.isEmpty()) {
        emit canvas_->statusMessage(trKo("하이라이트할 텍스트를 먼저 선택하세요."));
        return;
    }
    QJsonArray jsonRects;
    for (const QRectF& r : rects) {
        jsonRects.append(QJsonArray{r.left(), r.top(), r.right(), r.bottom()});
    }
    const AnnotStyle st = SettingsStore().annotStyle(QStringLiteral("highlight"));
    const QColor c(st.color);
    QJsonObject op{
        {QStringLiteral("action"), QStringLiteral("highlight")},
        {QStringLiteral("page"), page},
        {QStringLiteral("rects"), jsonRects},
        {QStringLiteral("opacity"), st.opacity},
    };
    if (c.isValid()) op.insert(QStringLiteral("color"), QJsonArray{c.redF(), c.greenF(), c.blueF()});
    if (applyReaderAnnotationOp(op, trKo("하이라이트를 추가했습니다 (Ctrl+S로 저장)."))) {
        canvas_->clearSelection();
        if (sidebarMode_ == QStringLiteral("annotations")) refreshAnnotationSidebar();
    }
}

void ReaderTab::highlightSelectionWithNote() {
    if (!canvas_ || !canvas_->hasDocument() || isEpub_) return;
    const int page = canvas_->selectionPage();
    const QVector<QRectF> rects = canvas_->selectionRects();
    if (page < 0 || rects.isEmpty()) {
        emit canvas_->statusMessage(trKo("하이라이트할 텍스트를 먼저 선택하세요."));
        return;
    }
    const QString snippet = canvas_->selectedText().simplified().left(80);
    const QString prompt = snippet.isEmpty()
                               ? trKo("메모 내용 (비워두면 하이라이트만 추가)")
                               : QStringLiteral("\"%1\"\n\n%2").arg(
                                     snippet, trKo("메모 내용 (비워두면 하이라이트만 추가)"));
    bool ok = false;
    const QString text = QInputDialog::getMultiLineText(
        this, trKo("하이라이트 + 메모 추가"), prompt, QString(), &ok);
    if (!ok) return;

    QJsonArray jsonRects;
    for (const QRectF& r : rects) {
        jsonRects.append(QJsonArray{r.left(), r.top(), r.right(), r.bottom()});
    }
    const QString trimmed = text.trimmed();
    const AnnotStyle st = SettingsStore().annotStyle(QStringLiteral("highlight"));
    const QColor c(st.color);
    QJsonObject op{
        {QStringLiteral("action"), QStringLiteral("highlight")},
        {QStringLiteral("page"), page},
        {QStringLiteral("rects"), jsonRects},
        {QStringLiteral("opacity"), st.opacity},
    };
    if (c.isValid()) op.insert(QStringLiteral("color"), QJsonArray{c.redF(), c.greenF(), c.blueF()});
    if (!trimmed.isEmpty()) {
        op.insert(QStringLiteral("contents"), trimmed);
    }
    const QString msg = trimmed.isEmpty()
                            ? trKo("하이라이트를 추가했습니다 (Ctrl+S로 저장).")
                            : trKo("하이라이트와 메모를 추가했습니다 (Ctrl+S로 저장).");
    if (applyReaderAnnotationOp(op, msg)) {
        canvas_->clearSelection();
        if (sidebarMode_ == QStringLiteral("annotations")) refreshAnnotationSidebar();
    }
}

void ReaderTab::addQuickNoteAt(int page, const QPointF& pagePt) {
    if (!canvas_ || !canvas_->hasDocument() || isEpub_ || page < 0) return;
    bool ok = false;
    const QString text = QInputDialog::getMultiLineText(
        this, trKo("메모 추가"), trKo("메모 내용"), QString(), &ok);
    if (!ok || text.trimmed().isEmpty()) return;
    const AnnotStyle st = SettingsStore().annotStyle(QStringLiteral("note"));
    const QColor c(st.color);
    QJsonObject op{
        {QStringLiteral("action"), QStringLiteral("note")},
        {QStringLiteral("page"), page},
        {QStringLiteral("x"), pagePt.x()},
        {QStringLiteral("y"), pagePt.y()},
        {QStringLiteral("text"), text},
        {QStringLiteral("opacity"), st.opacity},
    };
    if (c.isValid()) op.insert(QStringLiteral("color"), QJsonArray{c.redF(), c.greenF(), c.blueF()});
    if (applyReaderAnnotationOp(op, trKo("메모를 추가했습니다 (Ctrl+S로 저장)."))) {
        if (sidebarMode_ == QStringLiteral("annotations")) refreshAnnotationSidebar();
    }
}

void ReaderTab::underlineSelection() {
    if (!canvas_ || !canvas_->hasDocument() || isEpub_) return;
    const int page = canvas_->selectionPage();
    const QVector<QRectF> rects = canvas_->selectionRects();
    if (page < 0 || rects.isEmpty()) {
        emit canvas_->statusMessage(trKo("밑줄을 그을 텍스트를 먼저 선택하세요."));
        return;
    }
    QJsonArray jsonRects;
    for (const QRectF& r : rects) {
        jsonRects.append(QJsonArray{r.left(), r.top(), r.right(), r.bottom()});
    }
    const AnnotStyle st = SettingsStore().annotStyle(QStringLiteral("underline"));
    const QColor c(st.color);
    QJsonObject op{
        {QStringLiteral("action"), QStringLiteral("underline")},
        {QStringLiteral("page"), page},
        {QStringLiteral("rects"), jsonRects},
        {QStringLiteral("opacity"), st.opacity},
    };
    if (c.isValid()) op.insert(QStringLiteral("color"), QJsonArray{c.redF(), c.greenF(), c.blueF()});
    if (applyReaderAnnotationOp(op, trKo("밑줄을 추가했습니다 (Ctrl+S로 저장)."))) {
        canvas_->clearSelection();
        if (sidebarMode_ == QStringLiteral("annotations")) refreshAnnotationSidebar();
    }
}

void ReaderTab::strikeoutSelection() {
    if (!canvas_ || !canvas_->hasDocument() || isEpub_) return;
    const int page = canvas_->selectionPage();
    const QVector<QRectF> rects = canvas_->selectionRects();
    if (page < 0 || rects.isEmpty()) {
        emit canvas_->statusMessage(trKo("취소선을 그을 텍스트를 먼저 선택하세요."));
        return;
    }
    QJsonArray jsonRects;
    for (const QRectF& r : rects) {
        jsonRects.append(QJsonArray{r.left(), r.top(), r.right(), r.bottom()});
    }
    const AnnotStyle st = SettingsStore().annotStyle(QStringLiteral("strikeout"));
    const QColor c(st.color);
    QJsonObject op{
        {QStringLiteral("action"), QStringLiteral("strikeout")},
        {QStringLiteral("page"), page},
        {QStringLiteral("rects"), jsonRects},
        {QStringLiteral("opacity"), st.opacity},
    };
    if (c.isValid()) op.insert(QStringLiteral("color"), QJsonArray{c.redF(), c.greenF(), c.blueF()});
    if (applyReaderAnnotationOp(op, trKo("취소선을 추가했습니다 (Ctrl+S로 저장)."))) {
        canvas_->clearSelection();
        if (sidebarMode_ == QStringLiteral("annotations")) refreshAnnotationSidebar();
    }
}

void ReaderTab::startAnnotDrawMode(Dx12Canvas::EditOverlayMode mode) {
    if (!canvas_ || !canvas_->hasDocument() || isEpub_) return;
    const bool ro = QCoreApplication::arguments().contains(QStringLiteral("--read-only"));
    if (ro) return;
    if (isPdfAProtected()) {
        QMessageBox::information(
            this, QStringLiteral("Leaflet"),
            trKo("%1 문서는 읽기 전용으로 보호되어 있습니다.\n상단 배너에서 '편집 사용'을 눌러 잠금을 해제한 뒤 주석을 추가하세요.")
                .arg(pdfaLabel_));
        return;
    }
    if (isHwpx_) {
        QMessageBox::information(this, QStringLiteral("Leaflet"),
                                 trKo("한글 문서는 PDF 주석을 직접 추가할 수 없습니다."));
        return;
    }
    if (!editRestrictionReason_.isEmpty()) {
        QMessageBox::warning(this, trKo("편집할 수 없는 문서"), editRestrictionReason_);
        return;
    }
    const bool toggleOff = (canvas_->editOverlayMode() == mode);
    if (!toggleOff) {
        QString kind = QStringLiteral("line");
        if (mode == Dx12Canvas::EditOverlayMode::DrawAnnotRect) kind = QStringLiteral("square");
        else if (mode == Dx12Canvas::EditOverlayMode::DrawAnnotArrow) kind = QStringLiteral("line");
        else if (mode == Dx12Canvas::EditOverlayMode::DrawAnnotInk) kind = QStringLiteral("ink");
        const AnnotStyle st = SettingsStore().annotStyle(kind);
        canvas_->setAnnotDrawStyle(QColor(st.color), static_cast<float>(st.width), static_cast<float>(st.opacity));
        if (secondaryCanvas_) {
            secondaryCanvas_->setAnnotDrawStyle(QColor(st.color), static_cast<float>(st.width), static_cast<float>(st.opacity));
        }
    }
    canvas_->setEditOverlayMode(toggleOff ? Dx12Canvas::EditOverlayMode::None : mode);
    if (!toggleOff) {
        canvas_->setFocus();
        QString msg;
        if (mode == Dx12Canvas::EditOverlayMode::DrawAnnotRect) msg = trKo("페이지에 드래그해 사각형 주석을 그리세요 (Esc 취소).");
        else if (mode == Dx12Canvas::EditOverlayMode::DrawAnnotArrow) msg = trKo("페이지에 드래그해 화살표 주석을 그리세요 (Esc 취소).");
        else if (mode == Dx12Canvas::EditOverlayMode::DrawAnnotInk) msg = trKo("페이지에 자유롭게 필기하세요 (Esc 종료).");
        if (!msg.isEmpty()) emit canvas_->statusMessage(msg);
    } else {
        emit canvas_->statusMessage(trKo("주석 그리기 모드를 종료했습니다."));
    }
    updateInfoBanner();
    emit tabUpdated();
}

Dx12Canvas::EditOverlayMode ReaderTab::activeAnnotDrawMode() const {
    return canvas_ ? canvas_->editOverlayMode() : Dx12Canvas::EditOverlayMode::None;
}

bool ReaderTab::hasSelectedAnnotation() const {
    if (canvas_ && canvas_->hasSelectedAnnotation()) return true;
    if (secondaryCanvas_ && secondaryCanvas_->hasSelectedAnnotation()) return true;
    return false;
}

PdfAnnot ReaderTab::selectedAnnotation() const {
    if (canvas_ && canvas_->hasSelectedAnnotation()) return canvas_->selectedAnnotation();
    if (secondaryCanvas_ && secondaryCanvas_->hasSelectedAnnotation()) return secondaryCanvas_->selectedAnnotation();
    return PdfAnnot{};
}

void ReaderTab::applyAnnotStyleForKind(const QString& kind, const AnnotStyle& style) {
    SettingsStore().setAnnotStyle(kind, style);
    if (!canvas_) return;
    const Dx12Canvas::EditOverlayMode m = canvas_->editOverlayMode();
    const bool matchesDraw =
        (m == Dx12Canvas::EditOverlayMode::DrawAnnotRect && kind == QLatin1String("square")) ||
        (m == Dx12Canvas::EditOverlayMode::DrawAnnotArrow && kind == QLatin1String("line")) ||
        (m == Dx12Canvas::EditOverlayMode::DrawAnnotInk && kind == QLatin1String("ink"));
    if (matchesDraw) {
        const QColor col(style.color);
        canvas_->setAnnotDrawStyle(col, static_cast<float>(style.width), static_cast<float>(style.opacity));
        if (secondaryCanvas_) {
            secondaryCanvas_->setAnnotDrawStyle(col, static_cast<float>(style.width), static_cast<float>(style.opacity));
        }
    }
}

void ReaderTab::updateSelectedAnnotStyle(const QColor& color, double widthPt, double opacity) {
    if (!hasSelectedAnnotation() || isEpub_ || isHwpx_) return;
    const PdfAnnot a = selectedAnnotation();
    if (a.pageIndex < 0) return;
    const bool hasStroke = (a.type == QLatin1String("square") || a.type == QLatin1String("circle") ||
                            a.type == QLatin1String("line") || a.type == QLatin1String("ink") ||
                            a.type == QLatin1String("freetext"));
    QJsonObject op{
        {QStringLiteral("action"), QStringLiteral("update_annot_style")},
        {QStringLiteral("page"), a.pageIndex},
        {QStringLiteral("nm"), a.nm},
        {QStringLiteral("xref"), a.xref},
        {QStringLiteral("annot_type"), a.type},
        {QStringLiteral("rect"), QJsonArray{a.rect.left(), a.rect.top(), a.rect.right(), a.rect.bottom()}},
        {QStringLiteral("opacity"), std::clamp(opacity, 0.05, 1.0)},
    };
    if (color.isValid()) {
        op.insert(QStringLiteral("color"), QJsonArray{color.redF(), color.greenF(), color.blueF()});
    }
    if (hasStroke) {
        op.insert(QStringLiteral("width"), std::clamp(widthPt, 0.5, 24.0));
    }
    if (applyReaderAnnotationOp(op, trKo("주석 스타일을 변경했습니다 (Ctrl+S로 저장)."))) {
        if (sidebarMode_ == QStringLiteral("annotations")) refreshAnnotationSidebar();
    }
    // Also persist as the default for that annotation kind.
    AnnotStyle st;
    st.color = color.isValid() ? color.name().toLower() : SettingsStore().annotStyle(a.type).color;
    st.width = hasStroke ? std::clamp(widthPt, 0.5, 24.0) : 0.0;
    st.opacity = std::clamp(opacity, 0.05, 1.0);
    applyAnnotStyleForKind(a.type, st);
}

void ReaderTab::editSelectedAnnotationNote() {
    if (!hasSelectedAnnotation()) return;
    editCanvasAnnotation(selectedAnnotation());
}

void ReaderTab::deleteSelectedAnnotation() {
    if (!hasSelectedAnnotation()) return;
    deleteCanvasAnnotation(selectedAnnotation());
}

void ReaderTab::exportAnnotationsSummary() {
    if (!canvas_ || !canvas_->hasDocument() || renderPdfPath_.isEmpty() || isEpub_) return;
    const QFileInfo fi(displayPath_.isEmpty() ? renderPdfPath_ : displayPath_);
    const QString suggested = fi.dir().filePath(fi.completeBaseName() + QStringLiteral("_annotations.md"));
    const QString filter = trKo("Markdown 문서 (*.md);;텍스트 문서 (*.txt)");
    QString selectedFilter;
    QString dest = QFileDialog::getSaveFileName(
        this, trKo("주석 요약 내보내기"), suggested, filter, &selectedFilter);
    if (dest.isEmpty()) return;
    const bool isTxt = dest.endsWith(QStringLiteral(".txt"), Qt::CaseInsensitive) ||
                       selectedFilter.contains(QStringLiteral(".txt"), Qt::CaseInsensitive);
    if (!dest.endsWith(QStringLiteral(".md"), Qt::CaseInsensitive) &&
        !dest.endsWith(QStringLiteral(".txt"), Qt::CaseInsensitive)) {
        dest += isTxt ? QStringLiteral(".txt") : QStringLiteral(".md");
    }
    QJsonObject req{
        {QStringLiteral("tool"), QStringLiteral("export_annotations")},
        {QStringLiteral("source"), renderPdfPath_},
        {QStringLiteral("output"), dest},
        {QStringLiteral("format"), isTxt ? QStringLiteral("txt") : QStringLiteral("md")},
        {QStringLiteral("title"), fi.completeBaseName()},
    };
    const QString pw = PdfBridge::instance().passwordFor(displayPath_.isEmpty() ? renderPdfPath_ : displayPath_);
    if (!pw.isEmpty()) req.insert(QStringLiteral("password"), pw);
    QJsonObject reply;
    QString err;
    if (!runEditorWorkerSync(this, req, &reply, &err, 120000)) {
        QMessageBox::warning(this, trKo("주석 요약 내보내기"), err);
        return;
    }
    const int count = reply.value(QStringLiteral("count")).toInt(0);
    QMessageBox::information(
        this, trKo("주석 요약 내보내기"),
        trKo("주석 %1건을 내보냈습니다:\n%2").arg(count).arg(QDir::toNativeSeparators(dest)));
}

void ReaderTab::refreshAnnotationSidebar() {
    if (!annotSidebarList_ || !canvas_ || !canvas_->hasDocument() || renderPdfPath_.isEmpty()) return;
    const int gen = annotSidebarGenToken_->fetch_add(1, std::memory_order_relaxed) + 1;
    auto token = annotSidebarGenToken_;
    const QString pdf = renderPdfPath_;
    const int pc = canvas_->pageCount();
    annotSidebarList_->clear();
    QPointer<ReaderTab> self(this);
    QThreadPool::globalInstance()->start([self, token, gen, pdf, pc]() {
        struct Entry { int page; QRectF rect; QString label; };
        QVector<Entry> entries;
        for (int p = 0; p < pc; ++p) {
            if (token->load(std::memory_order_relaxed) != gen) return;
            const auto annots = PdfBridge::instance().pageAnnots(pdf, p);
            for (const auto& a : annots) {
                QString kind = a.type;
                if (a.type == QLatin1String("highlight")) kind = trKo("하이라이트");
                else if (a.type == QLatin1String("note")) kind = trKo("메모");
                else if (a.type == QLatin1String("underline")) kind = trKo("밑줄");
                else if (a.type == QLatin1String("strikeout")) kind = trKo("취소선");
                else if (a.type == QLatin1String("squiggly")) kind = trKo("물결 밑줄");
                else if (a.type == QLatin1String("freetext")) kind = trKo("텍스트");
                else if (a.type == QLatin1String("square")) kind = trKo("사각형");
                else if (a.type == QLatin1String("circle")) kind = trKo("원형");
                else if (a.type == QLatin1String("line")) kind = trKo("화살표 / 선");
                else if (a.type == QLatin1String("ink")) kind = trKo("자유 필기");
                const QString body = a.contents.trimmed().isEmpty() ? a.quote.trimmed() : a.contents.trimmed();
                const QString txt = body.isEmpty()
                                        ? trKo("%1쪽 · [%2]").arg(p + 1).arg(kind)
                                        : trKo("%1쪽 · [%2] %3").arg(p + 1).arg(kind, body.left(90));
                entries.append({p, a.rect, txt});
            }
        }
        QMetaObject::invokeMethod(qApp, [self, token, gen, entries = std::move(entries)]() {
            if (!self || token->load(std::memory_order_relaxed) != gen || !self->annotSidebarList_) return;
            self->annotSidebarList_->clear();
            if (entries.isEmpty()) {
                auto* empty = new QListWidgetItem(trKo("(주석 없음)"));
                empty->setFlags(Qt::NoItemFlags);
                self->annotSidebarList_->addItem(empty);
                return;
            }
            for (const auto& e : entries) {
                auto* it = new QListWidgetItem(e.label);
                it->setData(Qt::UserRole, e.page);
                it->setData(Qt::UserRole + 1, e.rect);
                self->annotSidebarList_->addItem(it);
            }
        }, Qt::QueuedConnection);
    });
}

void ReaderTab::setSplitMode(SplitMode mode) {
    if (!splitViewSplitter_ || !canvas_) return;
    splitMode_ = mode;
    if (mode == SplitMode::None) {
        if (secondaryCanvas_) secondaryCanvas_->clearDocument();
        if (secondaryPane_) secondaryPane_->setVisible(false);
        return;
    }
    if (!secondaryPane_) {
        secondaryPane_ = new QWidget(splitViewSplitter_);
        secondaryPane_->setObjectName(QStringLiteral("secondarySplitPane"));
        auto* grid2 = new QGridLayout(secondaryPane_);
        grid2->setContentsMargins(0, 0, 0, 0);
        grid2->setSpacing(0);
        secondaryCanvas_ = new Dx12Canvas(service_, secondaryPane_);
        secondaryCanvas_->setCpuMode(canvas_->isCpuMode());
        secondaryCanvas_->setDarkTheme(darkTheme_);
        secondaryCanvas_->setDocumentNight(docNight_);
        secondaryCanvas_->setMemoryCacheLimitMb(canvas_->memoryCacheLimitMb());
        secondaryCanvas_->setDisplayCalibrations(canvas_->displayCalibrations());
        secondaryCanvas_->setGridVisible(canvas_->isGridVisible());
        secondaryCanvas_->setPowerSaver(canvas_->powerSaver());
        vScroll2_ = new QScrollBar(Qt::Vertical, secondaryPane_);
        hScroll2_ = new QScrollBar(Qt::Horizontal, secondaryPane_);
        grid2->addWidget(secondaryCanvas_, 0, 0);
        grid2->addWidget(vScroll2_, 0, 1);
        grid2->addWidget(hScroll2_, 1, 0);
        grid2->setRowStretch(0, 1);
        grid2->setColumnStretch(0, 1);
        splitViewSplitter_->addWidget(secondaryPane_);

        connect(secondaryCanvas_, &Dx12Canvas::scrollMetricsChanged, this,
                [this](int maxX, int valX, int pageX, int maxY, int valY, int pageY) {
                    if (!vScroll2_ || !hScroll2_) return;
                    hScroll2_->blockSignals(true);
                    hScroll2_->setRange(0, maxX);
                    hScroll2_->setPageStep(pageX);
                    hScroll2_->setValue(valX);
                    hScroll2_->setVisible(maxX > 0);
                    hScroll2_->blockSignals(false);
                    vScroll2_->blockSignals(true);
                    vScroll2_->setRange(0, maxY);
                    vScroll2_->setPageStep(pageY);
                    vScroll2_->setValue(valY);
                    vScroll2_->setVisible(maxY > 0);
                    vScroll2_->blockSignals(false);
                });
        connect(vScroll2_, &QScrollBar::valueChanged, this, [this](int val) {
            if (secondaryCanvas_) secondaryCanvas_->setScrollY(static_cast<double>(val));
        });
        connect(hScroll2_, &QScrollBar::valueChanged, this, [this](int val) {
            if (secondaryCanvas_) secondaryCanvas_->setScrollX(static_cast<double>(val));
        });
        connect(secondaryCanvas_, &Dx12Canvas::addBookmarkRequested,
                this, &ReaderTab::addBookmarkAtCurrentPage);
        connect(secondaryCanvas_, &Dx12Canvas::noteAnnotClicked,
                this, &ReaderTab::editCanvasAnnotation);
        connect(secondaryCanvas_, &Dx12Canvas::annotEditRequested,
                this, &ReaderTab::editCanvasAnnotation);
        connect(secondaryCanvas_, &Dx12Canvas::annotDeleteRequested,
                this, &ReaderTab::deleteCanvasAnnotation);
        connect(secondaryCanvas_, &Dx12Canvas::exitPresentationRequested,
                this, &ReaderTab::exitPresentationRequested);
        connect(secondaryCanvas_, &Dx12Canvas::highlightSelectionRequested,
                this, &ReaderTab::highlightSelection);
        connect(secondaryCanvas_, &Dx12Canvas::highlightWithNoteRequested,
                this, &ReaderTab::highlightSelectionWithNote);
        connect(secondaryCanvas_, &Dx12Canvas::underlineSelectionRequested,
                this, &ReaderTab::underlineSelection);
        connect(secondaryCanvas_, &Dx12Canvas::strikeoutSelectionRequested,
                this, &ReaderTab::strikeoutSelection);
        connect(secondaryCanvas_, &Dx12Canvas::quickNoteAtRequested,
                this, &ReaderTab::addQuickNoteAt);
        connect(secondaryCanvas_, &Dx12Canvas::annotDrawModeRequested,
                this, &ReaderTab::startAnnotDrawMode);
        connect(secondaryCanvas_, &Dx12Canvas::annotSelectionChanged, this, [this](bool selected, const PdfAnnot& annot) {
            emit annotSelectionChanged(selected, annot);
        });
        connect(secondaryCanvas_, &Dx12Canvas::annotRectDrawn, this, [this](int page, const QRectF& rr) {
            if (secondaryCanvas_) secondaryCanvas_->setEditOverlayMode(Dx12Canvas::EditOverlayMode::None);
            const AnnotStyle st = SettingsStore().annotStyle(QStringLiteral("square"));
            const QColor c(st.color);
            QJsonObject op{
                {QStringLiteral("action"), QStringLiteral("annot_rect")},
                {QStringLiteral("page"), page},
                {QStringLiteral("rect"), QJsonArray{rr.left(), rr.top(), rr.right(), rr.bottom()}},
                {QStringLiteral("width"), st.width},
                {QStringLiteral("opacity"), st.opacity},
            };
            if (c.isValid()) op.insert(QStringLiteral("color"), QJsonArray{c.redF(), c.greenF(), c.blueF()});
            applyReaderAnnotationOp(op, trKo("사각형 주석을 추가했습니다 (Ctrl+S로 저장)."));
            if (sidebarMode_ == QStringLiteral("annotations")) refreshAnnotationSidebar();
        });
        connect(secondaryCanvas_, &Dx12Canvas::annotArrowDrawn, this, [this](int page, const QPointF& a, const QPointF& b) {
            if (secondaryCanvas_) secondaryCanvas_->setEditOverlayMode(Dx12Canvas::EditOverlayMode::None);
            const AnnotStyle st = SettingsStore().annotStyle(QStringLiteral("line"));
            const QColor c(st.color);
            QJsonObject op{
                {QStringLiteral("action"), QStringLiteral("annot_arrow")},
                {QStringLiteral("page"), page},
                {QStringLiteral("x0"), a.x()},
                {QStringLiteral("y0"), a.y()},
                {QStringLiteral("x1"), b.x()},
                {QStringLiteral("y1"), b.y()},
                {QStringLiteral("width"), st.width},
                {QStringLiteral("opacity"), st.opacity},
            };
            if (c.isValid()) op.insert(QStringLiteral("color"), QJsonArray{c.redF(), c.greenF(), c.blueF()});
            applyReaderAnnotationOp(op, trKo("화살표 주석을 추가했습니다 (Ctrl+S로 저장)."));
            if (sidebarMode_ == QStringLiteral("annotations")) refreshAnnotationSidebar();
        });
        connect(secondaryCanvas_, &Dx12Canvas::annotInkDrawn, this, [this](int page, const QVector<QPointF>& pts) {
            QJsonArray stroke;
            for (const QPointF& pt : pts) {
                stroke.append(QJsonArray{pt.x(), pt.y()});
            }
            const AnnotStyle st = SettingsStore().annotStyle(QStringLiteral("ink"));
            const QColor c(st.color);
            QJsonObject op{
                {QStringLiteral("action"), QStringLiteral("annot_ink")},
                {QStringLiteral("page"), page},
                {QStringLiteral("strokes"), QJsonArray{stroke}},
                {QStringLiteral("width"), st.width},
                {QStringLiteral("opacity"), st.opacity},
            };
            if (c.isValid()) op.insert(QStringLiteral("color"), QJsonArray{c.redF(), c.greenF(), c.blueF()});
            applyReaderAnnotationOp(op, trKo("자유 필기 주석을 추가했습니다 (Ctrl+S로 저장)."));
            if (sidebarMode_ == QStringLiteral("annotations")) refreshAnnotationSidebar();
        });
    }
    splitViewSplitter_->setOrientation(mode == SplitMode::Horizontal ? Qt::Horizontal : Qt::Vertical);
    secondaryPane_->setVisible(!presentationHidden_);
    if (!renderPdfPath_.isEmpty() && canvas_->hasDocument()) {
        const PdfInfo info = PdfBridge::instance().inspect(renderPdfPath_);
        if (info.ok) {
            secondaryCanvas_->setDocument(renderPdfPath_, info);
            secondaryCanvas_->applyViewState(
                canvas_->currentPage(), canvas_->zoom(), 0.0, canvas_->scrollY(),
                canvas_->isTwoPageMode(), canvas_->viewRotation());
        }
    }
    const int half = std::max(200, (mode == SplitMode::Horizontal ? splitViewSplitter_->width() : splitViewSplitter_->height()) / 2);
    splitViewSplitter_->setSizes({half, half});
}

void ReaderTab::startNotePlacement() {
    if (!canvas_ || !canvas_->hasDocument() || isEpub_) return;
    canvas_->setNotePlacementMode(!canvas_->isNotePlacementMode());
}

void ReaderTab::startSignaturePlacement() {
    if (!canvas_ || !canvas_->hasDocument() || renderPdfPath_.isEmpty() || isEpub_) return;
    if (isPdfAProtected()) {
        QMessageBox::information(
            this, QStringLiteral("Leaflet"),
            trKo("%1 문서는 읽기 전용으로 보호되어 있습니다.\n상단 배너에서 '편집 사용'을 눌러 잠금을 해제한 뒤 서명/도장을 삽입하세요.")
                .arg(pdfaLabel_));
        return;
    }
    if (isHwpx_) {
        QMessageBox::information(this, QStringLiteral("Leaflet"),
                                 trKo("한글 문서는 서명이나 도장을 직접 삽입할 수 없습니다."));
        return;
    }
    if (!editRestrictionReason_.isEmpty()) {
        QMessageBox::warning(this, trKo("편집할 수 없는 문서"), editRestrictionReason_);
        return;
    }
    if (PdfBridge::instance().isEncrypted(renderPdfPath_)) {
        QMessageBox::information(this, QStringLiteral("Leaflet"),
                                 trKo("암호화된 문서는 현재 서명이나 도장을 직접 삽입할 수 없습니다."));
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

void ReaderTab::unlockPdfAEditing() {
    if (!isPdfAProtected()) return;
    pdfaUnlocked_ = true;
    pdfaBannerDismissed_ = false;
    if (canvas_ && !formWidgets_.isEmpty()) {
        canvas_->setFormWidgets(formWidgets_, formEditable_);
    }
    updateOutlineEditability();
    updateInfoBanner();
    if (canvas_) {
        emit canvas_->statusMessage(
            trKo("%1 보호가 해제되어 편집할 수 있습니다. 저장 시 PDF/A 규격이 변경될 수 있습니다.")
                .arg(pdfaLabel_));
    }
    emit tabUpdated();
}

void ReaderTab::updateInfoBanner() {
    if (!infoBanner_ || !infoBannerLabel_ || !infoBannerActionBtn_ ||
        !infoBannerToggleBtn_ || !infoBannerCloseBtn_) return;
    if (embeddedInEditor_ || presentationHidden_) {
        infoBanner_->setVisible(false);
        return;
    }
    if (canvas_ && canvas_->editOverlayMode() == Dx12Canvas::EditOverlayMode::PlaceStamp) {
        infoBannerLabel_->setText(
            trKo("서명/도장 배치 모드 · 원하는 위치를 클릭하거나 드래그해 크기를 정하세요 (ESC로 취소)"));
        infoBannerActionBtn_->setVisible(false);
        infoBannerToggleBtn_->setVisible(false);
        infoBannerCloseBtn_->setText(trKo("취소"));
        infoBanner_->setVisible(true);
        return;
    }
    if (canvas_ && canvas_->editOverlayMode() == Dx12Canvas::EditOverlayMode::DrawAnnotRect) {
        infoBannerLabel_->setText(
            trKo("사각형 주석 모드 · 페이지에 드래그해 사각형을 그리세요 (ESC 또는 취소로 해제)"));
        infoBannerActionBtn_->setVisible(false);
        infoBannerToggleBtn_->setVisible(false);
        infoBannerCloseBtn_->setText(trKo("취소"));
        infoBanner_->setVisible(true);
        return;
    }
    if (canvas_ && canvas_->editOverlayMode() == Dx12Canvas::EditOverlayMode::DrawAnnotArrow) {
        infoBannerLabel_->setText(
            trKo("화살표 주석 모드 · 페이지에 드래그해 화살표를 그리세요 (ESC 또는 취소로 해제)"));
        infoBannerActionBtn_->setVisible(false);
        infoBannerToggleBtn_->setVisible(false);
        infoBannerCloseBtn_->setText(trKo("취소"));
        infoBanner_->setVisible(true);
        return;
    }
    if (canvas_ && canvas_->editOverlayMode() == Dx12Canvas::EditOverlayMode::DrawAnnotInk) {
        infoBannerLabel_->setText(
            trKo("자유 필기 (잉크) 모드 · 페이지에 드래그해 자유롭게 필기하세요 (ESC 또는 종료로 해제)"));
        infoBannerActionBtn_->setVisible(false);
        infoBannerToggleBtn_->setVisible(false);
        infoBannerCloseBtn_->setText(trKo("종료"));
        infoBanner_->setVisible(true);
        return;
    }
    if (isPdfAProtected() && !pdfaBannerDismissed_) {
        infoBannerLabel_->setText(
            trKo("%1 표준을 준수하는 문서입니다 · 변경을 방지하기 위해 읽기 전용으로 열렸습니다")
                .arg(pdfaLabel_));
        infoBannerActionBtn_->setText(trKo("편집 사용"));
        infoBannerActionBtn_->setVisible(true);
        infoBannerToggleBtn_->setVisible(false);
        infoBannerCloseBtn_->setText(trKo("닫기"));
        infoBanner_->setVisible(true);
        return;
    }
    if (formWidgetCount_ > 0 && !formBannerDismissed_) {
        if (isPdfAProtected()) {
            infoBannerLabel_->setText(
                trKo("양식 필드 %1개 · %2 읽기 전용 보호가 활성화되어 있습니다")
                    .arg(formWidgetCount_)
                    .arg(pdfaLabel_));
        } else if (formEditable_) {
            infoBannerLabel_->setText(
                trKo("입력 가능한 양식 필드 %1개 · 필드를 클릭해 바로 입력하고 저장할 수 있습니다")
                    .arg(formWidgetCount_));
        } else {
            infoBannerLabel_->setText(
                trKo("양식 필드 %1개 · 이 문서는 보안 또는 권한 제한으로 읽기 전용입니다")
                    .arg(formWidgetCount_));
        }
        infoBannerActionBtn_->setVisible(false);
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
        formWidgets_.clear();
        if (canvas_) canvas_->clearFormWidgets();
        updateInfoBanner();
        return;
    }
    const QString path = renderPdfPath_;
    const QString pw = PdfBridge::instance().passwordFor(path);
    const int gen = ++formGen_;
    if (formGenToken_) formGenToken_->store(gen, std::memory_order_relaxed);
    QPointer<ReaderTab> safeThis(this);
    const auto token = formGenToken_;
    QString program;
    QStringList args;
    QString workDir;
    resolveEditorWorkerCommand(program, args, workDir);

    QThreadPool::globalInstance()->start([safeThis, token, gen, path, pw, program, args, workDir]() {
        if (!token || token->load(std::memory_order_relaxed) != gen) return;
        QProcess proc;
        if (!workDir.isEmpty()) proc.setWorkingDirectory(workDir);
        proc.start(program, args);
        if (!proc.waitForStarted(5000)) return;
        QJsonObject req{
            {QStringLiteral("tool"), QStringLiteral("inspect_widgets")},
            {QStringLiteral("source"), path},
            {QStringLiteral("page"), -1},
        };
        if (!pw.isEmpty()) {
            req.insert(QStringLiteral("password"), pw);
        }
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
        const QString pdfaLabel = reply.value(QStringLiteral("pdfa")).toString();
        const QString editReason = reply.value(QStringLiteral("edit_restriction_reason")).toString();
        QMetaObject::invokeMethod(safeThis.data(), [safeThis, gen, widgets, editable, pdfaLabel, editReason]() {
            if (safeThis) safeThis->applyFormWidgets(gen, widgets, editable, pdfaLabel, editReason);
        }, Qt::QueuedConnection);
    });
}

void ReaderTab::applyFormWidgets(int gen, const QVector<PdfFormWidget>& widgets, bool editable,
                                 const QString& pdfaLabel, const QString& editRestrictionReason) {
    if (gen != formGen_) return;
    formWidgets_ = widgets;
    formWidgetCount_ = static_cast<int>(widgets.size());
    formEditable_ = editable;
    pdfaLabel_ = pdfaLabel;
    editRestrictionReason_ = editRestrictionReason;
    if (canvas_) {
        canvas_->setFormWidgets(widgets, editable && !isPdfAProtected());
    }
    updateOutlineEditability();
    updateInfoBanner();
    emit tabUpdated();
}

void ReaderTab::openAnnotationManager() {
    if (!canvas_ || !canvas_->hasDocument() || renderPdfPath_.isEmpty() || isEpub_) return;
    if (isHwpx_ && !displayPath_.endsWith(QStringLiteral(".hwpx"), Qt::CaseInsensitive)) return;
    if (!annotManager_) {
        AnnotationManagerDialog::Callbacks cb;
        cb.pdfPath = [this]() { return renderPdfPath_; };
        cb.displayPath = [this]() { return displayPath_.isEmpty() ? renderPdfPath_ : displayPath_; };
        cb.pageCount = [this]() { return canvas_ ? canvas_->pageCount() : 0; };
        cb.currentPage = [this]() { return canvas_ ? canvas_->currentPage() : 0; };
        cb.isHwpx = [this]() { return isHwpx_; };
        cb.loadHwpxMemos = [this](QString* errOut) -> QVector<PdfAnnot> {
            QVector<PdfAnnot> out;
            if (!displayPath_.endsWith(QStringLiteral(".hwpx"), Qt::CaseInsensitive)) return out;
            QString program, workDir;
            QStringList args;
            resolveEditorWorkerCommand(program, args, workDir);
            QProcess proc;
            if (!workDir.isEmpty()) proc.setWorkingDirectory(workDir);
            proc.start(program, args);
            if (!proc.waitForStarted(5000)) {
                if (errOut) *errOut = trKo("편집 워커를 시작할 수 없습니다.");
                return out;
            }
            const QJsonObject req{
                {QStringLiteral("tool"), QStringLiteral("hwpx_inspect")},
                {QStringLiteral("source"), displayPath_},
            };
            proc.write(QJsonDocument(req).toJson(QJsonDocument::Compact));
            proc.closeWriteChannel();
            if (!proc.waitForFinished(30000)) {
                proc.kill();
                if (errOut) *errOut = trKo("HWPX 메모 읽기가 시간 초과되었습니다.");
                return out;
            }
            const QJsonObject reply = QJsonDocument::fromJson(proc.readAllStandardOutput()).object();
            if (proc.exitCode() != 0 || !reply.value(QStringLiteral("ok")).toBool(true)) {
                if (errOut) *errOut = reply.value(QStringLiteral("error")).toString();
                return out;
            }
            for (const auto& v : reply.value(QStringLiteral("memos")).toArray()) {
                const QJsonObject o = v.toObject();
                PdfAnnot a;
                a.pageIndex = -1;
                a.xref = o.value(QStringLiteral("index")).toInt(out.size()) + 1;
                a.type = QStringLiteral("note");
                a.contents = o.value(QStringLiteral("text")).toString();
                a.author = o.value(QStringLiteral("author")).toString();
                const QString anchor = o.value(QStringLiteral("anchor_text")).toString().trimmed();
                a.quote = anchor.isEmpty() ? o.value(QStringLiteral("section")).toString() : anchor;
                out.append(a);
            }
            return out;
        };
        cb.onEditHwpxMemo = [this](int memoIndex, const QString& newText) -> bool {
            if (!displayPath_.endsWith(QStringLiteral(".hwpx"), Qt::CaseInsensitive)) return false;
            QJsonObject reply;
            QString err;
            const QJsonArray mArr{QJsonObject{
                {QStringLiteral("index"), memoIndex},
                {QStringLiteral("text"), newText},
            }};
            if (!runEditorWorkerSync(
                    this,
                    QJsonObject{
                        {QStringLiteral("tool"), QStringLiteral("hwpx_save")},
                        {QStringLiteral("source"), displayPath_},
                        {QStringLiteral("text_edits"), QJsonArray{}},
                        {QStringLiteral("memo_edits"), mArr},
                        {QStringLiteral("memo_deletes"), QJsonArray{}},
                        {QStringLiteral("memo_adds"), QJsonArray{}},
                    },
                    &reply, &err, 60000)) {
                QMessageBox::warning(this, trKo("HWPX 메모 수정"), err);
                return false;
            }
            reloadFromDiskPreservingView();
            if (canvas_) emit canvas_->statusMessage(trKo("HWPX 메모를 수정했습니다."));
            return true;
        };
        cb.onDeleteHwpxMemo = [this](int memoIndex) -> bool {
            if (!displayPath_.endsWith(QStringLiteral(".hwpx"), Qt::CaseInsensitive)) return false;
            QJsonObject reply;
            QString err;
            const QJsonArray dArr{memoIndex};
            if (!runEditorWorkerSync(
                    this,
                    QJsonObject{
                        {QStringLiteral("tool"), QStringLiteral("hwpx_save")},
                        {QStringLiteral("source"), displayPath_},
                        {QStringLiteral("text_edits"), QJsonArray{}},
                        {QStringLiteral("memo_edits"), QJsonArray{}},
                        {QStringLiteral("memo_deletes"), dArr},
                        {QStringLiteral("memo_adds"), QJsonArray{}},
                    },
                    &reply, &err, 60000)) {
                QMessageBox::warning(this, trKo("HWPX 메모 삭제"), err);
                return false;
            }
            reloadFromDiskPreservingView();
            if (canvas_) emit canvas_->statusMessage(trKo("HWPX 메모를 삭제했습니다."));
            return true;
        };
        cb.state = [this]() {
            AnnotationManagerDialog::State st;
            const bool ro = QCoreApplication::arguments().contains(QStringLiteral("--read-only"));
            if (isHwpx_) {
                st.editable = displayPath_.endsWith(QStringLiteral(".hwpx"), Qt::CaseInsensitive) &&
                              !ro && !embeddedInEditor_;
                st.canUndo = false;
                st.canRedo = false;
                st.canSave = false;
                return st;
            }
            st.editable = !isPdfAProtected() && editRestrictionReason_.isEmpty() && !ro &&
                          canvas_ && canvas_->hasDocument();
            st.canUndo = canUndoReaderAnnotation();
            st.canRedo = canRedoReaderAnnotation();
            st.canSave = hasUnsavedAnnotations();
            return st;
        };
        cb.onJump = [this](int pageIndex, const QRectF& rect) {
            goToPageWithHistory(pageIndex);
            if (canvas_) canvas_->setActiveAnnotationHighlight(pageIndex, rect);
        };
        cb.onJumpText = [this](const QString& text) {
            locateTextAndHighlight(text);
        };
        cb.onEdit = [this](const QJsonArray& ops, const QString& msg) {
            if (canvas_) canvas_->clearActiveAnnotationHighlight();
            if (ops.isEmpty()) return;
            for (const auto& ov : ops) {
                applyReaderAnnotationOp(ov.toObject(), msg);
            }
        };
        cb.onUndo = [this]() { undoReaderAnnotation(); };
        cb.onRedo = [this]() { redoReaderAnnotation(); };
        cb.onSave = [this]() { return saveReaderAnnotations(); };
        cb.onExportSummary = [this]() { exportAnnotationsSummary(); };
        cb.onStartDraw = [this](const QString& kind) {
            if (!canvas_) return;
            Dx12Canvas::EditOverlayMode mode = Dx12Canvas::EditOverlayMode::None;
            if (kind == QLatin1String("rect")) mode = Dx12Canvas::EditOverlayMode::DrawAnnotRect;
            else if (kind == QLatin1String("arrow")) mode = Dx12Canvas::EditOverlayMode::DrawAnnotArrow;
            else if (kind == QLatin1String("ink")) mode = Dx12Canvas::EditOverlayMode::DrawAnnotInk;
            if (mode == Dx12Canvas::EditOverlayMode::None) return;
            if (auto* w = window()) {
                w->raise();
                w->activateWindow();
            }
            if (canvas_->editOverlayMode() != mode) {
                startAnnotDrawMode(mode);
            } else {
                canvas_->setFocus();
            }
        };
        cb.onClosed = [this]() {
            if (canvas_) canvas_->clearActiveAnnotationHighlight();
        };
        annotManager_ = new AnnotationManagerDialog(std::move(cb), darkTheme_, this);
    }
    annotManager_->show();
    annotManager_->raise();
    annotManager_->activateWindow();
    annotManager_->refresh();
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
    if (sidecar.isEmpty() || displayPath_.isEmpty() || isHwpx_ || isEpub_) {
        if (errorOut) *errorOut = trKo("사이드카 경로를 결정할 수 없습니다.");
        return false;
    }
    const QString srcHash = sha256FileHex(displayPath_);
    if (srcHash.isEmpty()) {
        if (errorOut) *errorOut = trKo("원본 PDF 해시를 계산할 수 없습니다.");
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
        if (errorOut) *errorOut = trKo("주석 사이드카 파일 크기가 제한을 초과했습니다.");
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
    if (sidecar.isEmpty() || !QFileInfo::exists(sidecar) || isHwpx_ || isEpub_) return false;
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
    PdfBridge::instance().propagatePassword(displayPath_, annotSourceCopy_);
    const QString outPdf = annotTmpDir_->filePath(QStringLiteral("annot_%1.pdf").arg(++annotRev_));
    QJsonObject reply;
    QString err;
    if (!runEditorWorkerSync(
            this,
            QJsonObject{
                {QStringLiteral("source"), annotSourceCopy_},
                {QStringLiteral("operations"), ops},
                {QStringLiteral("output"), outPdf},
                {QStringLiteral("preserve_xrefs"), true},
            },
            &reply, &err, 30000)) {
        annotTmpDir_.reset();
        return false;
    }
    PdfBridge::instance().propagatePassword(displayPath_, outPdf);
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
    if (isPdfAProtected()) {
        QMessageBox::information(
            this, QStringLiteral("Leaflet"),
            trKo("%1 문서는 읽기 전용으로 보호되어 있습니다.\n상단 배너에서 '편집 사용'을 눌러 잠금을 해제한 뒤 주석을 추가하세요.")
                .arg(pdfaLabel_));
        return false;
    }
    if (isHwpx_) {
        QMessageBox::information(this, QStringLiteral("Leaflet"),
                                 trKo("한글 문서는 PDF 주석을 직접 추가할 수 없습니다."));
        return false;
    }
    if (!editRestrictionReason_.isEmpty()) {
        QMessageBox::warning(this, trKo("편집할 수 없는 문서"), editRestrictionReason_);
        return false;
    }
    if (!annotTmpDir_ || !annotTmpDir_->isValid()) {
        annotTmpDir_ = std::make_unique<QTemporaryDir>();
        if (!annotTmpDir_->isValid()) {
            QMessageBox::warning(this, QStringLiteral("Leaflet"),
                                 trKo("주석 임시 폴더를 만들 수 없습니다."));
            return false;
        }
        annotSourceCopy_ = annotTmpDir_->filePath(QStringLiteral("base.pdf"));
        if (!QFile::copy(displayPath_, annotSourceCopy_)) {
            annotTmpDir_.reset();
            QMessageBox::warning(this, QStringLiteral("Leaflet"),
                                 trKo("주석 작업 사본을 만들 수 없습니다."));
            return false;
        }
        PdfBridge::instance().propagatePassword(displayPath_, annotSourceCopy_);
        annotWorkingPdf_ = annotSourceCopy_;
        annotHistory_ = QJsonArray{};
        annotCursor_ = 0;
        annotSavedCursor_ = 0;
    }
    QJsonArray nextOps;
    for (int i = 0; i < annotCursor_ && i < annotHistory_.size(); ++i) {
        nextOps.append(annotHistory_.at(i));
    }
    QJsonObject stampedOp = op;
    const QString opAction = stampedOp.value(QStringLiteral("action")).toString();
    const bool isCreateAnnotOp =
        (opAction == QLatin1String("highlight") ||
         opAction == QLatin1String("underline") ||
         opAction == QLatin1String("strikeout") ||
         opAction == QLatin1String("annot_rect") ||
         opAction == QLatin1String("annot_arrow") ||
         opAction == QLatin1String("annot_ink") ||
         opAction == QLatin1String("note"));
    if (isCreateAnnotOp && stampedOp.value(QStringLiteral("nm")).toString().trimmed().isEmpty()) {
        stampedOp.insert(QStringLiteral("nm"), QUuid::createUuid().toString(QUuid::WithoutBraces));
    }
    nextOps.append(stampedOp);
    const QString outPdf = annotTmpDir_->filePath(QStringLiteral("annot_%1.pdf").arg(++annotRev_));
    QJsonObject reply;
    QString err;
    if (!runEditorWorkerSync(
            this,
            QJsonObject{
                {QStringLiteral("source"), annotSourceCopy_},
                {QStringLiteral("operations"), nextOps},
                {QStringLiteral("output"), outPdf},
                {QStringLiteral("preserve_xrefs"), true},
            },
            &reply, &err, 30000)) {
        QMessageBox::warning(this, QStringLiteral("Leaflet"),
                             err.isEmpty() ? trKo("주석 적용에 실패했습니다.") : err);
        return false;
    }
    PdfBridge::instance().propagatePassword(displayPath_, outPdf);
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
    const QString prevWorking = annotWorkingPdf_;
    annotWorkingPdf_ = outPdf;
    if (!prevWorking.isEmpty() && prevWorking != annotSourceCopy_ && prevWorking != annotWorkingPdf_) {
        QFile::remove(prevWorking);
    }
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
    if (annotManager_) annotManager_->syncExternalState();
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
                    {QStringLiteral("preserve_xrefs"), true},
                },
                &reply, &err, 30000)) {
            QMessageBox::warning(this, QStringLiteral("Leaflet"), err);
            return false;
        }
        PdfBridge::instance().propagatePassword(displayPath_, targetPdf);
    }
    const ReadingPosition savedPos = captureViewState();
    const int changedPage = (nextCursor >= 0 && nextCursor < annotHistory_.size())
                                ? annotHistory_.at(nextCursor).toObject().value(QStringLiteral("page")).toInt(-1)
                                : -1;
    QString reloadErr;
    if (!reloadEditedPdf(targetPdf, changedPage, &reloadErr)) return false;
    applyViewState(savedPos);
    annotCursor_ = nextCursor;
    const QString prevWorking = annotWorkingPdf_;
    annotWorkingPdf_ = targetPdf;
    if (!prevWorking.isEmpty() && prevWorking != annotSourceCopy_ && prevWorking != annotWorkingPdf_) {
        QFile::remove(prevWorking);
    }
    if (annotSidecarMode_) {
        QString sidecarErr;
        if (saveAnnotationSidecar(&sidecarErr)) {
            annotSavedCursor_ = annotCursor_;
        } else {
            QMessageBox::warning(this, trKo("주석 저장 실패"), sidecarErr);
        }
    }
    emit canvas_->statusMessage(trKo("주석 작업을 실행 취소했습니다."));
    if (annotManager_) annotManager_->syncExternalState();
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
                {QStringLiteral("preserve_xrefs"), true},
            },
            &reply, &err, 30000)) {
        QMessageBox::warning(this, QStringLiteral("Leaflet"), err);
        return false;
    }
    PdfBridge::instance().propagatePassword(displayPath_, targetPdf);
    const ReadingPosition savedPos = captureViewState();
    const int changedPage = (annotCursor_ >= 0 && annotCursor_ < annotHistory_.size())
                                ? annotHistory_.at(annotCursor_).toObject().value(QStringLiteral("page")).toInt(-1)
                                : -1;
    QString reloadErr;
    if (!reloadEditedPdf(targetPdf, changedPage, &reloadErr)) return false;
    applyViewState(savedPos);
    annotCursor_ = nextCursor;
    const QString prevWorking = annotWorkingPdf_;
    annotWorkingPdf_ = targetPdf;
    if (!prevWorking.isEmpty() && prevWorking != annotSourceCopy_ && prevWorking != annotWorkingPdf_) {
        QFile::remove(prevWorking);
    }
    if (annotSidecarMode_) {
        QString sidecarErr;
        if (saveAnnotationSidecar(&sidecarErr)) {
            annotSavedCursor_ = annotCursor_;
        } else {
            QMessageBox::warning(this, trKo("주석 저장 실패"), sidecarErr);
        }
    }
    emit canvas_->statusMessage(trKo("주석 작업을 다시 실행했습니다."));
    if (annotManager_) annotManager_->syncExternalState();
    emit tabUpdated();
    return true;
}

bool ReaderTab::saveReaderAnnotations() {
    if (!hasUnsavedAnnotations() || annotWorkingPdf_.isEmpty() || displayPath_.isEmpty()) return true;
    QFile src(annotWorkingPdf_);
    QSaveFile dst(displayPath_);
    if (!src.open(QIODevice::ReadOnly) || !dst.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(this, trKo("저장 실패"), trKo("원본 파일을 열 수 없습니다."));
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
    emit canvas_->statusMessage(trKo("주석 변경 사항을 저장했습니다."));
    if (annotManager_) annotManager_->syncExternalState();
    emit tabUpdated();
    return true;
}

bool ReaderTab::saveReaderAnnotationsAs() {
    const bool hasAnnotWorking = !annotWorkingPdf_.isEmpty() && QFileInfo::exists(annotWorkingPdf_);
    QString srcPath;
    if (hasAnnotWorking) {
        srcPath = annotWorkingPdf_;
    } else if (!displayPath_.isEmpty() && QFileInfo::exists(displayPath_)) {
        srcPath = displayPath_;
    } else {
        srcPath = renderPdfPath_;
    }
    if (srcPath.isEmpty() || !QFileInfo::exists(srcPath)) return false;
    const QString sourceForEnc = displayPath_.isEmpty() ? srcPath : displayPath_;
    const SaveAsDialogResult res = showWindowsSavePdfDialog(
        this,
        hasAnnotWorking ? trKo("주석 사본을 다른 이름으로 저장") : trKo("다른 이름으로 저장"),
        sourceForEnc,
        true,
        PdfBridge::instance().isEncrypted(sourceForEnc));
    if (!res.accepted || res.filePath.isEmpty()) return false;
    QString dest = res.filePath;
    if (!dest.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive)) {
        dest += QStringLiteral(".pdf");
    }
    if (res.options.hasAnyOption()) {
        const QString basePath = displayPath_.isEmpty() ? srcPath : displayPath_;
        if (!applySavePdfOptionsWithWorker(this, srcPath, dest, QJsonArray{}, basePath, res.options)) {
            return false;
        }
        emit canvas_->statusMessage(
            (hasAnnotWorking ? trKo("주석 사본을 저장했습니다: %1")
                             : trKo("다른 이름으로 저장했습니다: %1"))
                .arg(QFileInfo(dest).fileName()));
        return true;
    }
    auto normPath = [](const QString& p) {
        return QDir::cleanPath(QFileInfo(p).absoluteFilePath());
    };
    const QString normDest = normPath(dest);
    const QString normSrc = normPath(srcPath);
    if (!hasAnnotWorking && normDest.compare(normSrc, Qt::CaseInsensitive) == 0) {
        emit canvas_->statusMessage(
            trKo("다른 이름으로 저장했습니다: %1").arg(QFileInfo(dest).fileName()));
        return true;
    }
    QFile src(srcPath);
    QSaveFile dst(dest);
    if (!src.open(QIODevice::ReadOnly) || !dst.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(this, trKo("저장 실패"), trKo("대상 파일을 열 수 없습니다."));
        return false;
    }
    while (!src.atEnd()) {
        const QByteArray chunk = src.read(1048576);
        if (chunk.isEmpty() || dst.write(chunk) != chunk.size()) {
            src.close();
            QMessageBox::warning(this, trKo("저장 실패"), dst.errorString());
            return false;
        }
    }
    src.close();
    if (!dst.commit()) {
        QMessageBox::warning(this, trKo("저장 실패"), dst.errorString());
        return false;
    }
    if (hasAnnotWorking && !displayPath_.isEmpty() &&
        normDest.compare(normPath(displayPath_), Qt::CaseInsensitive) == 0) {
        annotSavedCursor_ = annotCursor_;
        if (annotManager_) annotManager_->syncExternalState();
        emit tabUpdated();
    }
    emit canvas_->statusMessage(
        (hasAnnotWorking ? trKo("주석 사본을 저장했습니다: %1")
                         : trKo("다른 이름으로 저장했습니다: %1"))
            .arg(QFileInfo(dest).fileName()));
    return true;
}

void ReaderTab::addBookmarkAtCurrentPage() {
    if (!canvas_ || !canvas_->hasDocument()) return;
    const int page = canvas_->currentPage();
    QString defaultTitle = trKo("페이지 %1").arg(page + 1);
    const QString sel = canvas_->selectedText().trimmed();
    if (!sel.isEmpty()) {
        const QString firstLine = sel.section(QLatin1Char('\n'), 0, 0).simplified();
        if (!firstLine.isEmpty()) {
            defaultTitle = firstLine.left(60);
        }
    }
    bool ok = false;
    const QString title = QInputDialog::getText(
        this, trKo("책갈피 추가"), trKo("제목"),
        QLineEdit::Normal, defaultTitle, &ok);
    if (!ok || title.trimmed().isEmpty()) return;
    if (isEpub_) {
        SettingsStore st;
        QVector<PdfOutlineItem> items = st.epubBookmarks(displayPath_);
        PdfOutlineItem bm;
        bm.level = 1;
        bm.title = title.trimmed();
        bm.page = page;
        items.append(bm);
        st.setEpubBookmarks(displayPath_, items);
        startOutlineLoad();
        emit canvas_->statusMessage(trKo("책갈피를 추가했습니다."));
        return;
    }
    QJsonArray ops;
    ops.append(QJsonObject{
        {QStringLiteral("action"), QStringLiteral("bookmark")},
        {QStringLiteral("page"), page},
        {QStringLiteral("text"), title.trimmed()},
    });
    applyInPlaceEdit(ops, trKo("책갈피를 추가했습니다."), false);
}

void ReaderTab::importBookmarksFromTxt() {
    if (!canvas_ || !canvas_->hasDocument()) return;
    const QString file = QFileDialog::getOpenFileName(
        this, trKo("TXT에서 책갈피 가져오기"), QString(), trKo("텍스트 파일 (*.txt);;모든 파일 (*)"));
    if (file.isEmpty()) return;
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QMessageBox::warning(this, trKo("책갈피 가져오기"), trKo("파일을 열 수 없습니다."));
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
        QMessageBox::information(this, trKo("책갈피 가져오기"),
                                 trKo("가져올 수 있는 책갈피 항목이 없습니다. ('제목<탭>페이지' 형식)"));
        return;
    }
    if (QMessageBox::question(
            this, trKo("책갈피 가져오기"),
            trKo("책갈피 %1개로 기존 책갈피를 교체할까요?").arg(entries.size())) != QMessageBox::Yes) {
        return;
    }
    QJsonArray ops;
    ops.append(QJsonObject{
        {QStringLiteral("action"), QStringLiteral("replace_bookmarks")},
        {QStringLiteral("entries"), entries},
    });
    applyInPlaceEdit(ops, trKo("책갈피 %1개를 가져왔습니다.").arg(entries.size()), false);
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
    connect(menu.addAction(trKo("현재 페이지 책갈피 추가 (Ctrl+B)")),
            &QAction::triggered, this, &ReaderTab::addBookmarkAtCurrentPage);
    if (validItem) {
        menu.addSeparator();
        connect(menu.addAction(trKo("이름 바꾸기...")), &QAction::triggered, this, [this, item, idx]() {
            bool ok = false;
            const QString cur = item->text(0);
            const QString next = QInputDialog::getText(
                this, trKo("책갈피 이름 바꾸기"), trKo("새 이름"), QLineEdit::Normal, cur, &ok);
            if (!ok || next.trimmed().isEmpty() || next.trimmed() == cur) return;
            QJsonArray ops;
            ops.append(QJsonObject{
                {QStringLiteral("action"), QStringLiteral("rename_bookmark")},
                {QStringLiteral("index"), idx},
                {QStringLiteral("title"), next.trimmed()},
            });
            applyInPlaceEdit(ops, trKo("책갈피 이름을 변경했습니다."), false);
        });
        QTreeWidgetItem* parent = item->parent();
        const int siblingCount = parent ? parent->childCount() : outlineTree_->topLevelItemCount();
        const int siblingIdx = parent ? parent->indexOfChild(item) : outlineTree_->indexOfTopLevelItem(item);

        auto buildSwapSubtreeOrder = [&](int dir) -> QJsonArray {
            QVector<QPair<int, int>> flat;
            std::function<void(QTreeWidgetItem*)> collect = [&](QTreeWidgetItem* node) {
                if (!node || node->isDisabled() || !node->data(0, Qt::UserRole + 1).isValid()) return;
                const int lvl = std::max(1, node->data(0, Qt::UserRole + 2).toInt());
                flat.append({lvl, node->data(0, Qt::UserRole + 1).toInt()});
                for (int c = 0; c < node->childCount(); ++c) {
                    collect(node->child(c));
                }
            };
            for (int i = 0; i < outlineTree_->topLevelItemCount(); ++i) {
                collect(outlineTree_->topLevelItem(i));
            }
            auto subtreeRange = [&](QTreeWidgetItem* node) -> QPair<int, int> {
                const int targetIdx = node->data(0, Qt::UserRole + 1).toInt();
                int start = -1;
                for (int i = 0; i < flat.size(); ++i) {
                    if (flat[i].second == targetIdx) {
                        start = i;
                        break;
                    }
                }
                if (start < 0) return {-1, -1};
                const int lvl = flat[start].first;
                int end = start + 1;
                while (end < flat.size() && flat[end].first > lvl) ++end;
                return {start, end};
            };
            QTreeWidgetItem* other = parent
                                         ? parent->child(siblingIdx + dir)
                                         : outlineTree_->topLevelItem(siblingIdx + dir);
            if (!other) return {};
            QTreeWidgetItem* firstNode = (dir < 0) ? other : item;
            QTreeWidgetItem* secondNode = (dir < 0) ? item : other;
            const auto r1 = subtreeRange(firstNode);
            const auto r2 = subtreeRange(secondNode);
            if (r1.first < 0 || r2.first < 0 || r1.second != r2.first) return {};
            QVector<QPair<int, int>> nextFlat;
            nextFlat.reserve(flat.size());
            for (int i = 0; i < r1.first; ++i) nextFlat.append(flat[i]);
            for (int i = r2.first; i < r2.second; ++i) nextFlat.append(flat[i]);
            for (int i = r1.first; i < r1.second; ++i) nextFlat.append(flat[i]);
            for (int i = r2.second; i < flat.size(); ++i) nextFlat.append(flat[i]);
            QJsonArray order;
            for (const auto& p : nextFlat) {
                order.append(QJsonArray{p.first, p.second});
            }
            return order;
        };

        QAction* upAct = menu.addAction(trKo("위로 이동"));
        upAct->setEnabled(siblingIdx > 0);
        connect(upAct, &QAction::triggered, this, [this, buildSwapSubtreeOrder]() {
            const QJsonArray order = buildSwapSubtreeOrder(-1);
            if (order.isEmpty()) return;
            QJsonArray ops;
            ops.append(QJsonObject{
                {QStringLiteral("action"), QStringLiteral("reorder_bookmarks")},
                {QStringLiteral("order"), order},
            });
            applyInPlaceEdit(ops, trKo("책갈피 순서를 변경했습니다."), false);
        });
        QAction* downAct = menu.addAction(trKo("아래로 이동"));
        downAct->setEnabled(siblingIdx >= 0 && siblingIdx + 1 < siblingCount);
        connect(downAct, &QAction::triggered, this, [this, buildSwapSubtreeOrder]() {
            const QJsonArray order = buildSwapSubtreeOrder(1);
            if (order.isEmpty()) return;
            QJsonArray ops;
            ops.append(QJsonObject{
                {QStringLiteral("action"), QStringLiteral("reorder_bookmarks")},
                {QStringLiteral("order"), order},
            });
            applyInPlaceEdit(ops, trKo("책갈피 순서를 변경했습니다."), false);
        });
        menu.addSeparator();
        connect(menu.addAction(trKo("삭제")), &QAction::triggered, this, [this, idx]() {
            QJsonArray ops;
            ops.append(QJsonObject{
                {QStringLiteral("action"), QStringLiteral("delete_bookmark")},
                {QStringLiteral("index"), idx},
            });
            applyInPlaceEdit(ops, trKo("책갈피를 삭제했습니다."), false);
        });
    }
    menu.addSeparator();
    connect(menu.addAction(trKo("TXT에서 책갈피 가져오기...")),
            &QAction::triggered, this, &ReaderTab::importBookmarksFromTxt);
    menu.exec(outlineTree_->viewport()->mapToGlobal(pos));
}

void ReaderTab::exportHancomPdf() {
    if (!isHwpx_ || renderPdfPath_.isEmpty() || !QFileInfo::exists(renderPdfPath_)) return;
    const QFileInfo fi(displayPath_);
    const QString suggested = fi.dir().filePath(fi.completeBaseName() + QStringLiteral(".pdf"));
    const SaveAsDialogResult res = showWindowsSavePdfDialog(
        this, trKo("다른 이름으로 저장"), suggested, true);
    if (!res.accepted || res.filePath.isEmpty()) return;
    QString dest = res.filePath;
    if (!dest.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive)) dest += QStringLiteral(".pdf");
    if (res.options.hasAnyOption()) {
        if (!applySavePdfOptionsWithWorker(this, renderPdfPath_, dest, QJsonArray{}, suggested, res.options)) {
            return;
        }
        emit canvas_->statusMessage(trKo("다른 이름으로 저장했습니다: %1").arg(QFileInfo(dest).fileName()));
        return;
    }
    QFile src(renderPdfPath_);
    QSaveFile dst(dest);
    if (!src.open(QIODevice::ReadOnly) || !dst.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(this, trKo("다른 이름으로 저장"), trKo("파일을 저장할 수 없습니다."));
        return;
    }
    while (!src.atEnd()) {
        const QByteArray chunk = src.read(1048576);
        if (chunk.isEmpty() || dst.write(chunk) != chunk.size()) {
            src.close();
            QMessageBox::warning(this, trKo("다른 이름으로 저장"), trKo("복사 중 오류가 발생했습니다."));
            return;
        }
    }
    src.close();
    if (!dst.commit()) {
        QMessageBox::warning(this, trKo("다른 이름으로 저장"), dst.errorString());
        return;
    }
    emit canvas_->statusMessage(trKo("다른 이름으로 저장했습니다: %1").arg(QFileInfo(dest).fileName()));
}

void ReaderTab::reloadFromDiskPreservingView() {
    if (displayPath_.isEmpty()) return;
    if (isEpub_) {
        const ReadingPosition pos = captureViewState();
        applyEpubRelayout(false);
        if (pos.valid && canvas_) {
            canvas_->setZoom(pos.zoom);
        }
        return;
    }
    if (isHwpx_) {
        hwpxSavedView_ = captureViewState();
        if (hwpxWatcher_ && !hwpxWatcher_->files().contains(displayPath_) && QFileInfo::exists(displayPath_)) {
            hwpxWatcher_->addPath(displayPath_);
        }
        QString err;
        startHwpxConversion(displayPath_, &err);
        return;
    }
    const ReadingPosition pos = captureViewState();
    QJsonArray pendingOps;
    const bool wasSidecar = annotSidecarLoaded_;
    const bool wasSaved = !hasUnsavedAnnotations();
    const bool hadActive = (annotCursor_ > 0) && (hasUnsavedAnnotations() || wasSidecar);
    if (hadActive) {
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
        if (hadActive && !pendingOps.isEmpty() && annotWorkingPdf_.isEmpty()) {
            annotTmpDir_ = std::make_unique<QTemporaryDir>();
            if (annotTmpDir_->isValid()) {
                annotSourceCopy_ = annotTmpDir_->filePath(QStringLiteral("base.pdf"));
                if (QFile::copy(displayPath_, annotSourceCopy_)) {
                    PdfBridge::instance().propagatePassword(displayPath_, annotSourceCopy_);
                    const QString outPdf = annotTmpDir_->filePath(QStringLiteral("annot_%1.pdf").arg(++annotRev_));
                    QJsonObject reply;
                    QString rerr;
                    if (runEditorWorkerSync(
                            this,
                            QJsonObject{
                                {QStringLiteral("source"), annotSourceCopy_},
                                {QStringLiteral("operations"), pendingOps},
                                {QStringLiteral("output"), outPdf},
                                {QStringLiteral("preserve_xrefs"), true},
                            },
                            &reply, &rerr, 30000)) {
                        PdfBridge::instance().propagatePassword(displayPath_, outPdf);
                        QString reloadErr;
                        if (reloadEditedPdf(outPdf, -1, &reloadErr)) {
                            annotHistory_ = pendingOps;
                            annotCursor_ = static_cast<int>(pendingOps.size());
                            annotWorkingPdf_ = outPdf;
                            annotSidecarLoaded_ = wasSidecar;
                            if (wasSidecar && annotSidecarMode_) {
                                QString sidecarErr;
                                saveAnnotationSidecar(&sidecarErr);
                            }
                            annotSavedCursor_ = wasSaved ? annotCursor_ : 0;
                        }
                    }
                }
            }
        }
        const int pc = canvas_->pageCount();
        if (pc > 0) {
            QVector<int> cleaned;
            for (int hp : navHistory_) {
                const int cp = std::clamp(hp, 0, pc - 1);
                if (cleaned.isEmpty() || cleaned.last() != cp) {
                    cleaned.append(cp);
                }
            }
            navHistory_ = cleaned;
            navHistoryIdx_ = navHistory_.isEmpty()
                                 ? -1
                                 : std::clamp(navHistoryIdx_, 0, static_cast<int>(navHistory_.size()) - 1);
        } else {
            navHistory_.clear();
            navHistoryIdx_ = -1;
        }
        applyViewState(pos);
        if (isSearchOpen() && !lastSearchedQuery_.isEmpty()) {
            runSearch();
        }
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
    if (searchGenToken_) {
        searchGenToken_->store(searchGen_, std::memory_order_relaxed);
    }
    searchHits_.clear();
    lastSearchedQuery_.clear();
    currentHitIndex_ = -1;
    searchCountLabel_->clear();
    searchResultList_->clear();
    if (searchOcrBanner_) searchOcrBanner_->setVisible(false);
    if (searchThumbFilterBtn_) {
        searchThumbFilterBtn_->blockSignals(true);
        searchThumbFilterBtn_->setChecked(true);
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
    if (searchGenToken_) {
        searchGenToken_->store(searchGen_, std::memory_order_relaxed);
    }
    const QString query = searchEdit_->text().trimmed();
    lastSearchedQuery_ = query;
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
    searchThreadPool().start(
        new SearchTask(QPointer<ReaderTab>(this), searchGen_, searchGenToken_, renderPdfPath_,
                       std::move(sizes), canvas_->currentPage(), query, inMemoryOcrByPage_));
}

void ReaderTab::cancelInMemorySearchOcr() {
    if (searchOcrProc_) {
        QProcess* proc = searchOcrProc_.data();
        searchOcrProc_ = nullptr;
        if (proc->state() != QProcess::NotRunning) {
            proc->kill();
            proc->waitForFinished(1500);
        }
        proc->deleteLater();
    }
    searchOcrLineBuf_.clear();
    if (searchTempOcrBtn_) {
        searchTempOcrBtn_->setText(trKo("임시 OCR 검색"));
    }
}

void ReaderTab::startInMemorySearchOcr() {
    if (isHwpx_ || renderPdfPath_.isEmpty() || !canvas_ || canvas_->pageCount() <= 0) return;
    cancelInMemorySearchOcr();

    const int pc = canvas_->pageCount();
    const int start = std::clamp(canvas_->currentPage(), 0, pc - 1);
    QJsonArray jsonPages;
    for (int offset = 0; offset < pc; ++offset) {
        const int p = (start + offset) % pc;
        if (!inMemoryOcrByPage_.contains(p)) {
            jsonPages.append(p);
        }
    }
    if (jsonPages.isEmpty()) {
        runSearch();
        return;
    }

    QString program, workDir;
    QStringList args;
    resolveOcrWorkerCommand(program, args, workDir);
    auto* proc = new QProcess(this);
    if (!workDir.isEmpty()) proc->setWorkingDirectory(workDir);
    searchOcrProc_ = proc;
    searchOcrLineBuf_.clear();
    searchOcrTotalPages_ = jsonPages.size();
    searchOcrDonePages_ = 0;
    if (searchTempOcrBtn_) searchTempOcrBtn_->setText(trKo("인식 중지"));
    searchCountLabel_->setText(trKo("임시 OCR 인식 중... (0 / %1쪽)").arg(searchOcrTotalPages_));

    connect(proc, &QProcess::readyReadStandardOutput, this, [this, proc]() {
        if (searchOcrProc_.data() != proc) return;
        searchOcrLineBuf_.append(proc->readAllStandardOutput());
        int nl = -1;
        while ((nl = searchOcrLineBuf_.indexOf('\n')) >= 0) {
            const QByteArray line = searchOcrLineBuf_.left(nl).trimmed();
            searchOcrLineBuf_.remove(0, nl + 1);
            if (!line.startsWith('{')) continue;
            const QJsonObject obj = QJsonDocument::fromJson(line).object();
            if (obj.value(QStringLiteral("type")).toString() == QLatin1String("page")) {
                const int p = obj.value(QStringLiteral("page")).toInt(-1);
                if (p >= 0) {
                    QVector<InMemoryOcrItem> items;
                    for (const auto& v : obj.value(QStringLiteral("items")).toArray()) {
                        const QJsonArray arr = v.toArray();
                        if (arr.size() < 5) continue;
                        const QString txt = arr[4].toString().trimmed();
                        if (txt.isEmpty()) continue;
                        items.append(InMemoryOcrItem{
                            QRectF(QPointF(arr[0].toDouble(), arr[1].toDouble()),
                                   QPointF(arr[2].toDouble(), arr[3].toDouble())).normalized(),
                            txt,
                        });
                    }
                    inMemoryOcrByPage_.insert(p, std::move(items));
                }
                ++searchOcrDonePages_;
                searchCountLabel_->setText(
                    trKo("임시 OCR 인식 중... (%1 / %2쪽)")
                        .arg(searchOcrDonePages_)
                        .arg(searchOcrTotalPages_));
            }
        }
    });
    connect(proc, &QProcess::errorOccurred, this, [this, proc](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart || searchOcrProc_.data() != proc) return;
        searchOcrProc_ = nullptr;
        proc->deleteLater();
        if (searchTempOcrBtn_) searchTempOcrBtn_->setText(trKo("임시 OCR 검색"));
        if (canvas_) emit canvas_->statusMessage(trKo("OCR 워커를 시작할 수 없습니다."));
    });
    connect(proc, &QProcess::finished, this, [this, proc](int, QProcess::ExitStatus) {
        if (searchOcrProc_.data() != proc) return;
        searchOcrProc_ = nullptr;
        proc->deleteLater();
        if (searchTempOcrBtn_) searchTempOcrBtn_->setText(trKo("임시 OCR 검색"));
        if (!lastSearchedQuery_.isEmpty()) {
            runSearch();
        }
    });

    QJsonObject job{
        {QStringLiteral("path"), renderPdfPath_},
        {QStringLiteral("pages"), jsonPages},
        {QStringLiteral("engine"), QStringLiteral("rapidocr")},
        {QStringLiteral("preprocess"), false},
    };
    const QString pw = PdfBridge::instance().passwordFor(renderPdfPath_);
    if (!pw.isEmpty()) job.insert(QStringLiteral("password"), pw);
    proc->start(program, args);
    proc->write(QJsonDocument(job).toJson(QJsonDocument::Compact) + '\n');
    proc->closeWriteChannel();
}

void ReaderTab::applySearchProgress(int gen, int donePages, int totalPages) {
    if (gen != searchGen_) return;
    searchCountLabel_->setText(trKo("검색 중... (%1 / %2쪽)").arg(donePages).arg(totalPages));
}

void ReaderTab::applySearchResults(int gen, const QVector<Dx12Canvas::SearchHit>& hits, bool likelyScanned) {
    if (gen != searchGen_) return;
    searchHits_ = hits;
    searchResultList_->setUpdatesEnabled(false);
    searchResultList_->clear();
    if (hits.isEmpty()) {
        searchResultList_->setUpdatesEnabled(true);
        currentHitIndex_ = -1;
        searchCountLabel_->setText(trKo("결과 없음"));
        thumbs_->setSearchHitOverlay({}, canvas_->viewRotation());
        thumbs_->clearPageFilter();
        canvas_->setSearchHighlights({}, -1);
        if (searchOcrBanner_) {
            const bool ro = QCoreApplication::arguments().contains(QStringLiteral("--read-only"));
            const bool editable = editRestrictionReason_.isEmpty() && !isPdfAProtected();
            const bool canTempOcr = likelyScanned && !isHwpx_ && !isEpub_ && inMemoryOcrByPage_.size() < canvas_->pageCount();
            searchOcrBanner_->setVisible(canTempOcr);
            if (searchTempOcrBtn_) searchTempOcrBtn_->setVisible(canTempOcr);
            if (searchOcrBtn_) searchOcrBtn_->setVisible(!ro && editable);
        }
        applySearchThumbnailFilter();
        return;
    }
    if (searchOcrBanner_) searchOcrBanner_->setVisible(false);

    const QString query = searchEdit_->text().trimmed();
    for (int i = 0; i < hits.size(); ++i) {
        auto* item = new QListWidgetItem(
            trKo("%1쪽 · \"%2\" (#%3)").arg(hits[i].pageIndex + 1).arg(query).arg(i + 1));
        item->setData(Qt::UserRole, i);
        searchResultList_->addItem(item);
    }
    searchResultList_->setUpdatesEnabled(true);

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
    if (sidebarStack_->currentWidget() == thumbs_ && hits[best].pageIndex >= 0 &&
        hits[best].pageIndex < thumbs_->count()) {
        const QSignalBlocker blocker(thumbs_);
        thumbs_->setCurrentRow(hits[best].pageIndex);
        thumbs_->scrollToItem(thumbs_->item(hits[best].pageIndex));
    }
    requestVisibleThumbnails();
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
        thumbs_->updateItemSizes();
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
        thumbs_->setViewRotation(canvas_->viewRotation());
    }
}

bool ReaderTab::isSearchOcrOfferVisible() const {
    return searchOcrBanner_ && !searchOcrBanner_->isHidden();
}

int ReaderTab::visibleThumbnailCount() const {
    return thumbs_ ? thumbs_->visibleThumbnailCount() : 0;
}

int ReaderTab::renderedVisibleThumbnailCount() const {
    return thumbs_ ? thumbs_->renderedVisibleThumbnailCount() : 0;
}

void ReaderTab::nextSearchHit() {
    if (sidebarMode_ != QStringLiteral("search")) {
        openSearch();
        return;
    }
    if (searchDebounce_.isActive() || searchEdit_->text().trimmed() != lastSearchedQuery_) {
        searchDebounce_.stop();
        runSearch();
        return;
    }
    if (searchHits_.isEmpty()) {
        runSearch();
        return;
    }
    currentHitIndex_ = (currentHitIndex_ + 1) % searchHits_.size();
    updateSearchCountLabel();
    recordHistory(searchHits_[currentHitIndex_].pageIndex);
    if (sidebarMode_ == QStringLiteral("search") && thumbs_) {
        const int hp = searchHits_[currentHitIndex_].pageIndex;
        if (hp >= 0 && hp < thumbs_->count()) {
            const QSignalBlocker blocker(thumbs_);
            thumbs_->setCurrentRow(hp);
            thumbs_->scrollToItem(thumbs_->item(hp));
        }
    }
    canvas_->scrollToSearchHit(currentHitIndex_);
    emit tabUpdated();
}

void ReaderTab::prevSearchHit() {
    if (sidebarMode_ != QStringLiteral("search")) {
        openSearch();
        return;
    }
    if (searchDebounce_.isActive() || searchEdit_->text().trimmed() != lastSearchedQuery_) {
        searchDebounce_.stop();
        runSearch();
        return;
    }
    if (searchHits_.isEmpty()) {
        runSearch();
        return;
    }
    currentHitIndex_ = (currentHitIndex_ - 1 + searchHits_.size()) % searchHits_.size();
    updateSearchCountLabel();
    recordHistory(searchHits_[currentHitIndex_].pageIndex);
    if (sidebarMode_ == QStringLiteral("search") && thumbs_) {
        const int hp = searchHits_[currentHitIndex_].pageIndex;
        if (hp >= 0 && hp < thumbs_->count()) {
            const QSignalBlocker blocker(thumbs_);
            thumbs_->setCurrentRow(hp);
            thumbs_->scrollToItem(thumbs_->item(hp));
        }
    }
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
    syncRulers();
}

EditorWindow* ReaderTab::embeddedEditor() const {
    return embeddedEditor_.data();
}

bool ReaderTab::isEditing() const {
    return !embeddedEditor_.isNull();
}

void ReaderTab::attachEditor(EditorWindow* editor) {
    if (!editor || !modeStack_) return;
    if (embeddedEditor_ == editor) {
        modeStack_->setCurrentWidget(editor);
        return;
    }
    detachEditor();
    embeddedEditor_ = editor;
    modeStack_->addWidget(editor);
    modeStack_->setCurrentWidget(editor);
    emit tabUpdated();
}

void ReaderTab::detachEditor() {
    if (!embeddedEditor_) return;
    EditorWindow* ed = embeddedEditor_.data();
    embeddedEditor_ = nullptr;
    if (modeStack_) {
        modeStack_->removeWidget(ed);
        modeStack_->setCurrentWidget(readerPage_);
    }
    ed->deleteLater();
    emit tabUpdated();
}

bool ReaderTab::locateTextAndHighlight(const QString& needle) {
    const QString cleaned = needle.simplified();
    if (cleaned.isEmpty() || renderPdfPath_.isEmpty() || !canvas_ || canvas_->pageCount() <= 0) {
        return false;
    }
    QStringList probes{cleaned};
    if (cleaned.size() > 24) {
        probes.append(cleaned.left(24));
    }
    if (cleaned.size() > 12) {
        probes.append(cleaned.left(12));
    }
    const int pageCount = canvas_->pageCount();
    const int startPage = std::clamp(canvas_->currentPage(), 0, pageCount - 1);
    for (const QString& q : probes) {
        void* handle = PdfBridge::instance().openSearchDocument(renderPdfPath_);
        if (handle) {
            const auto hits = PdfBridge::instance().searchChunk(handle, q, 0, pageCount, 1);
            PdfBridge::instance().closeSearchDocument(handle);
            if (!hits.isEmpty()) {
                const auto& h = hits.first();
                goToPageWithHistory(h.pageIndex);
                canvas_->setActiveAnnotationHighlight(h.pageIndex, h.rect);
                return true;
            }
        } else {
            for (int off = 0; off < pageCount; ++off) {
                const int p = (startPage + off) % pageCount;
                const auto rects = PdfBridge::instance().searchPage(renderPdfPath_, p, q);
                if (!rects.isEmpty()) {
                    goToPageWithHistory(p);
                    canvas_->setActiveAnnotationHighlight(p, rects.first());
                    return true;
                }
            }
        }
    }
    return false;
}

bool ReaderTab::openDockedHwpxEditor() {
    if (!isHwpx_ || !displayPath_.endsWith(QStringLiteral(".hwpx"), Qt::CaseInsensitive) || !splitter_) {
        return false;
    }
    if (hwpxEditorPanel_) {
        hwpxEditorPanel_->setVisible(true);
        hwpxEditorPanel_->raise();
        hwpxEditorPanel_->setFocus(Qt::OtherFocusReason);
        return true;
    }
    HwpxEditorPanelCallbacks cb;
    cb.onLocateText = [this](const QString& snippet) {
        locateTextAndHighlight(snippet);
    };
    cb.onSaved = [this]() {
        reloadFromDiskPreservingView();
    };
    cb.onCloseRequested = [this]() {
        closeDockedHwpxEditor();
    };
    QWidget* panel = createHwpxEditorPanel(displayPath_, darkTheme_, std::move(cb), splitter_);
    if (!panel) return false;
    hwpxEditorPanel_ = panel;
    splitter_->addWidget(panel);
    const int idx = splitter_->indexOf(panel);
    if (idx >= 0) {
        splitter_->setCollapsible(idx, false);
        splitter_->setStretchFactor(idx, 0);
    }
    QList<int> sizes = splitter_->sizes();
    if (sizes.size() >= 3) {
        const int sideW = sidebarContainer_ && sidebarContainer_->isVisible() ? sizes[0] : 0;
        const int totalW = std::max(900, splitter_->width());
        const int panelW = std::clamp(totalW / 3, 340, 460);
        sizes[0] = sideW;
        sizes[1] = std::max(320, totalW - sideW - panelW);
        sizes[2] = panelW;
        splitter_->setSizes(sizes);
    }
    return true;
}

void ReaderTab::closeDockedHwpxEditor() {
    if (!hwpxEditorPanel_) return;
    QWidget* panel = hwpxEditorPanel_.data();
    hwpxEditorPanel_ = nullptr;
    panel->setParent(nullptr);
    panel->deleteLater();
}

QString ReaderTab::tabTitle(const QString& badgeMode) const {
    const QString baseName = displayPath_.isEmpty() ? trKo("새 탭") : QFileInfo(displayPath_).fileName();
    if (isEditing()) {
        return (embeddedEditor_->isDirty() ? QStringLiteral("* ") : QString()) +
               trKo("편집 · ") + baseName;
    }
    const QString name = hasUnsavedAnnotations() ? (QStringLiteral("* ") + baseName) : baseName;
    const QString docLabel = hancomLabel_.isEmpty() ? QStringLiteral("HWPX") : hancomLabel_;
    if (preparing_) {
        return trKo("%1 [%2 준비 중]").arg(name, docLabel);
    }
    if (badgeMode == QStringLiteral("none")) {
        return name;
    }
    const QString cs = (isHwpx_ || isEpub_)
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
        return trKo("%1 [읽기/%2]").arg(name, dev);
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
        normalized != QStringLiteral("search") &&
        normalized != QStringLiteral("annotations")) {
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
        if (canvas_) syncOutlineToPage(canvas_->currentPage());
    } else if (normalized == QStringLiteral("search")) {
        sidebarContainer_->setVisible(true);
        searchBar_->setVisible(true);
        sidebarTitleBtn_->setText(trKo("문서에서 찾기"));
        applySearchThumbnailFilter();
    } else if (normalized == QStringLiteral("annotations")) {
        sidebarContainer_->setVisible(true);
        searchBar_->setVisible(false);
        sidebarTitleBtn_->setText(trKo("주석 목록"));
        sidebarStack_->setCurrentWidget(annotSidebarWidget_);
        refreshAnnotationSidebar();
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

bool ReaderTab::isInfoBannerVisible() const {
    return infoBanner_ && infoBanner_->isVisible();
}

void ReaderTab::setPresentationChromeHidden(bool hidden) {
    presentationHidden_ = hidden;
    canvas_->setPresentationMode(hidden);
    if (hidden) {
        sidebarContainer_->setVisible(false);
        vScroll_->setVisible(false);
        hScroll_->setVisible(false);
        if (epubBar_) epubBar_->setVisible(false);
        if (rulerCorner_) rulerCorner_->setVisible(false);
        if (hRuler_) hRuler_->setVisible(false);
        if (vRuler_) vRuler_->setVisible(false);
        if (secondaryPane_) secondaryPane_->setVisible(false);
    } else {
        setSidebarMode(sidebarMode_);
        vScroll_->setVisible(vScroll_->maximum() > 0);
        hScroll_->setVisible(hScroll_->maximum() > 0);
        if (epubBar_) epubBar_->setVisible(isEpub_);
        if (rulerCorner_) rulerCorner_->setVisible(rulersVisible_);
        if (hRuler_) hRuler_->setVisible(rulersVisible_);
        if (vRuler_) vRuler_->setVisible(rulersVisible_);
        if (rulersVisible_) syncRulers();
        if (secondaryPane_ && splitMode_ != SplitMode::None) secondaryPane_->setVisible(true);
    }
    updateInfoBanner();
}

void ReaderTab::setRulersVisible(bool visible) {
    rulersVisible_ = visible;
    const bool show = visible && !presentationHidden_;
    if (rulerCorner_) rulerCorner_->setVisible(show);
    if (hRuler_) hRuler_->setVisible(show);
    if (vRuler_) vRuler_->setVisible(show);
    if (show) syncRulers();
}

void ReaderTab::setGridVisible(bool visible) {
    if (canvas_) canvas_->setGridVisible(visible);
    if (secondaryCanvas_) secondaryCanvas_->setGridVisible(visible);
}

void ReaderTab::syncRulers() {
    if (!hRuler_ || !vRuler_ || !canvas_ || !rulersVisible_) return;
    const bool hasDoc = canvas_->hasDocument();
    const QRectF vr = canvas_->activePageViewportRect();
    const double pxPerMm = canvas_->zoom() * (72.0 / 25.4);
    hRuler_->setMetrics(vr.left(), vr.width(), pxPerMm, hasDoc);
    vRuler_->setMetrics(vr.top(), vr.height(), pxPerMm, hasDoc);
}

void ReaderTab::applyTheme(bool dark, bool docNight) {
    darkTheme_ = dark;
    docNight_ = docNight;
    canvas_->setDarkTheme(dark);
    canvas_->setDocumentNight(docNight);
    if (secondaryCanvas_) {
        secondaryCanvas_->setDarkTheme(dark);
        secondaryCanvas_->setDocumentNight(docNight);
    }
    if (hRuler_) hRuler_->setDarkTheme(dark);
    if (vRuler_) vRuler_->setDarkTheme(dark);
    if (rulerCorner_) {
        rulerCorner_->setStyleSheet(dark
            ? QStringLiteral("QLabel { background:#252526; color:#a1a1aa; font-size:9px; border-right:1px solid #3e3e42; border-bottom:1px solid #3e3e42; }")
            : QStringLiteral("QLabel { background:#f3f3f3; color:#5f6368; font-size:9px; border-right:1px solid #d4d4d4; border-bottom:1px solid #d4d4d4; }"));
    }
    if (annotManager_) annotManager_->applyTheme(dark);
    if (epubBar_) applyEpubBarTheme(dark);
    if (isEpub_ && epubLayout_.theme == QLatin1String("auto") && canvas_ && canvas_->hasDocument()) {
        applyEpubRelayout(false);
    }
}

void ReaderTab::buildEpubBar(QWidget* parent, QVBoxLayout* rightVBox) {
    epubBar_ = new QWidget(parent);
    epubBar_->setObjectName(QStringLiteral("epubReflowBar"));
    epubBar_->setVisible(false);
    auto* barLayout = new QHBoxLayout(epubBar_);
    barLayout->setContentsMargins(10, 4, 10, 4);
    barLayout->setSpacing(6);

    auto* badge = new QLabel(QStringLiteral("EPUB"), epubBar_);
    badge->setStyleSheet(QStringLiteral("font-weight: 600; font-size: 11px; padding: 1px 6px; border-radius: 3px; background: #0f6cbd; color: #ffffff;"));
    barLayout->addWidget(badge);

    epubFontMinusBtn_ = new QToolButton(epubBar_);
    epubFontMinusBtn_->setText(QStringLiteral("A−"));
    epubFontMinusBtn_->setToolTip(trKo("글꼴 축소"));
    epubFontMinusBtn_->setAutoRaise(true);
    epubFontLabel_ = new QLabel(QStringLiteral("13 pt"), epubBar_);
    epubFontLabel_->setMinimumWidth(42);
    epubFontLabel_->setAlignment(Qt::AlignCenter);
    epubFontPlusBtn_ = new QToolButton(epubBar_);
    epubFontPlusBtn_->setText(QStringLiteral("A+"));
    epubFontPlusBtn_->setToolTip(trKo("글꼴 확대"));
    epubFontPlusBtn_->setAutoRaise(true);
    barLayout->addWidget(epubFontMinusBtn_);
    barLayout->addWidget(epubFontLabel_);
    barLayout->addWidget(epubFontPlusBtn_);

    barLayout->addSpacing(8);
    barLayout->addWidget(new QLabel(trKo("여백"), epubBar_));
    epubMarginCombo_ = new QComboBox(epubBar_);
    epubMarginCombo_->addItem(trKo("좁게"), 18);
    epubMarginCombo_->addItem(trKo("보통"), 36);
    epubMarginCombo_->addItem(trKo("넓게"), 64);
    barLayout->addWidget(epubMarginCombo_);

    barLayout->addSpacing(6);
    barLayout->addWidget(new QLabel(trKo("테마"), epubBar_));
    epubThemeCombo_ = new QComboBox(epubBar_);
    epubThemeCombo_->addItem(trKo("자동"), QStringLiteral("auto"));
    epubThemeCombo_->addItem(trKo("밝게"), QStringLiteral("light"));
    epubThemeCombo_->addItem(trKo("세피아"), QStringLiteral("sepia"));
    epubThemeCombo_->addItem(trKo("어둡게"), QStringLiteral("dark"));
    barLayout->addWidget(epubThemeCombo_);

    barLayout->addSpacing(6);
    epubAutoReflowBtn_ = new QToolButton(epubBar_);
    epubAutoReflowBtn_->setText(trKo("창 폭 맞춤"));
    epubAutoReflowBtn_->setToolTip(trKo("창 크기가 바뀔 때 EPUB 페이지를 자동으로 다시 배치합니다."));
    epubAutoReflowBtn_->setCheckable(true);
    epubAutoReflowBtn_->setChecked(true);
    barLayout->addWidget(epubAutoReflowBtn_);

    barLayout->addStretch(1);
    epubExportPdfBtn_ = new QToolButton(epubBar_);
    epubExportPdfBtn_->setText(trKo("PDF로 저장..."));
    epubExportPdfBtn_->setToolTip(trKo("현재 레이아웃 그대로 PDF 파일로 저장합니다."));
    barLayout->addWidget(epubExportPdfBtn_);

    connect(epubFontMinusBtn_, &QToolButton::clicked, this, [this]() {
        epubLayout_.fontSize = std::clamp(epubLayout_.fontSize - 1.0f, 9.0f, 28.0f);
        syncEpubBarControls();
        applyEpubRelayout(true);
    });
    connect(epubFontPlusBtn_, &QToolButton::clicked, this, [this]() {
        epubLayout_.fontSize = std::clamp(epubLayout_.fontSize + 1.0f, 9.0f, 28.0f);
        syncEpubBarControls();
        applyEpubRelayout(true);
    });
    connect(epubMarginCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        if (epubRelayouting_) return;
        epubLayout_.marginPt = epubMarginCombo_->currentData().toInt();
        applyEpubRelayout(true);
    });
    connect(epubThemeCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        if (epubRelayouting_) return;
        epubLayout_.theme = epubThemeCombo_->currentData().toString();
        applyEpubRelayout(true);
    });
    connect(epubAutoReflowBtn_, &QToolButton::toggled, this, [this](bool on) {
        if (epubRelayouting_) return;
        epubAutoReflow_ = on;
        SettingsStore().setEpubAutoReflow(on);
        applyEpubRelayout(true);
    });
    connect(epubExportPdfBtn_, &QToolButton::clicked, this, &ReaderTab::exportEpubToPdf);

    applyEpubBarTheme(darkTheme_);
    rightVBox->addWidget(epubBar_, 0);
}

void ReaderTab::applyEpubBarTheme(bool dark) {
    if (!epubBar_) return;
    epubBar_->setStyleSheet(dark
        ? QStringLiteral("#epubReflowBar { background: #252526; border-bottom: 1px solid #3e3e42; color: #e4e4e7; }")
        : QStringLiteral("#epubReflowBar { background: #f3f3f3; border-bottom: 1px solid #d4d4d4; color: #1f2328; }"));
}

void ReaderTab::syncEpubBarControls() {
    if (!epubBar_) return;
    const bool prev = epubRelayouting_;
    epubRelayouting_ = true;
    if (epubFontLabel_) {
        epubFontLabel_->setText(QStringLiteral("%1 pt").arg(static_cast<int>(std::round(epubLayout_.fontSize))));
    }
    if (epubMarginCombo_) {
        const int idx = epubMarginCombo_->findData(epubLayout_.marginPt);
        epubMarginCombo_->setCurrentIndex(idx >= 0 ? idx : 1);
    }
    if (epubThemeCombo_) {
        const int idx = epubThemeCombo_->findData(epubLayout_.theme);
        epubThemeCombo_->setCurrentIndex(idx >= 0 ? idx : 0);
    }
    if (epubAutoReflowBtn_) {
        epubAutoReflowBtn_->setChecked(epubAutoReflow_);
    }
    epubRelayouting_ = prev;
}

void ReaderTab::computeEpubPageSize(float& outW, float& outH) const {
    if (!epubAutoReflow_ || !canvas_ || canvas_->width() < 240 || canvas_->height() < 240) {
        outW = 520.0f;
        outH = 740.0f;
        return;
    }
    const double vw = static_cast<double>(canvas_->width()) - 48.0;
    const double vh = static_cast<double>(canvas_->height()) - 32.0;
    outW = static_cast<float>(std::clamp(vw * 0.75, 320.0, 960.0));
    outH = static_cast<float>(std::clamp(vh * 0.75, 440.0, 1280.0));
}

bool ReaderTab::effectiveEpubDarkTheme() const {
    const QString t = epubLayout_.theme.toLower();
    if (t == QLatin1String("dark")) return true;
    if (t == QLatin1String("light") || t == QLatin1String("sepia")) return false;
    return darkTheme_ || docNight_;
}

void ReaderTab::applyEpubRelayout(bool persistPrefs) {
    if (!isEpub_ || displayPath_.isEmpty() || !canvas_ || epubRelayouting_) return;
    epubRelayouting_ = true;
    if (persistPrefs) {
        SettingsStore st;
        st.setEpubFontSize(epubLayout_.fontSize);
        st.setEpubMarginPt(epubLayout_.marginPt);
        st.setEpubTheme(epubLayout_.theme);
        st.setEpubAutoReflow(epubAutoReflow_);
    }
    float nw = 520.0f;
    float nh = 740.0f;
    computeEpubPageSize(nw, nh);
    epubLayout_.width = nw;
    epubLayout_.height = nh;
    const QString css = buildEpubUserCss(epubLayout_, effectiveEpubDarkTheme());
    const int curPage = canvas_->currentPage();
    const double curZoom = canvas_->zoom();
    const bool twoPage = canvas_->isTwoPageMode();
    const int rot = canvas_->viewRotation();
    const QString activeQuery = searchEdit_ ? searchEdit_->text().trimmed() : QString();

    int newPage = curPage;
    const PdfInfo info = PdfBridge::instance().relayoutEpub(
        displayPath_, curPage, nw, nh, epubLayout_.fontSize, css, &newPage);
    if (!info.ok) {
        epubRelayouting_ = false;
        if (!info.error.isEmpty()) emit canvas_->statusMessage(info.error);
        return;
    }

    canvas_->setDocument(displayPath_, info);
    canvas_->setEpubNativeThemeActive(true);
    canvas_->applyViewState(
        std::clamp(newPage, 0, std::max(0, info.pageCount - 1)),
        curZoom, 0.0, 0.0, twoPage, rot);
    if (secondaryCanvas_ && splitMode_ != SplitMode::None) {
        const ReadingPosition sp{
            std::clamp(secondaryCanvas_->currentPage(), 0, std::max(0, info.pageCount - 1)),
            secondaryCanvas_->zoom(),
            0.0, 0.0,
            secondaryCanvas_->isTwoPageMode(),
            secondaryCanvas_->viewRotation(),
            true,
        };
        secondaryCanvas_->setDocument(displayPath_, info);
        secondaryCanvas_->setEpubNativeThemeActive(true);
        secondaryCanvas_->applyViewState(sp.page, sp.zoom, sp.scrollX, sp.scrollY, sp.twoPage, sp.rotation);
    }
    populateThumbnails();
    startOutlineLoad();
    if (!activeQuery.isEmpty()) {
        runSearch();
    }
    syncEpubBarControls();
    epubRelayouting_ = false;
    emit tabUpdated();
}

void ReaderTab::exportEpubToPdf() {
    if (!isEpub_ || displayPath_.isEmpty()) return;
    const QFileInfo fi(displayPath_);
    const QString suggested = fi.dir().filePath(fi.completeBaseName() + QStringLiteral(".pdf"));
    QString dest = QFileDialog::getSaveFileName(
        this, trKo("PDF로 저장"), suggested, trKo("PDF 파일 (*.pdf)"));
    if (dest.isEmpty()) return;
    if (!dest.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive)) {
        dest += QStringLiteral(".pdf");
    }
    QString err;
    if (!PdfBridge::instance().convertToPdf(displayPath_, dest, &err)) {
        QMessageBox::warning(this, trKo("PDF로 저장"), err.isEmpty() ? trKo("PDF 변환에 실패했습니다.") : err);
        return;
    }
    emit canvas_->statusMessage(trKo("PDF로 저장했습니다: %1").arg(QFileInfo(dest).fileName()));
}

