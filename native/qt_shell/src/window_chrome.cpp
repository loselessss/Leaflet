#include "window_chrome.h"
#include "i18n.h"

#include "fluent_theme.h"

#include <QAbstractButton>
#include <QApplication>
#include <QColor>
#include <QEvent>
#include <QHBoxLayout>
#include <QIcon>
#include <QMenuBar>
#include <QMouseEvent>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QRectF>
#include <QSize>
#include <QTabBar>
#include <QVBoxLayout>
#include <QWindow>
#include <algorithm>
#include <cmath>
#include <dwmapi.h>
#include <windows.h>
#include <windowsx.h>

namespace {

class TabCloseButton : public QAbstractButton {
public:
    explicit TabCloseButton(QWidget* parent = nullptr)
        : QAbstractButton(parent) {
        setObjectName(QStringLiteral("tabCloseButton"));
        setFixedSize(18, 18);
        setFocusPolicy(Qt::NoFocus);
        setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover, true);
        setToolTip(trKo("탭 닫기"));
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const bool dark = palette().color(QPalette::Window).lightness() < 128;
        if (isDown() || underMouse()) {
            const QColor bg = isDown()
                                  ? (dark ? QColor(255, 255, 255, 42) : QColor(0, 0, 0, 32))
                                  : (dark ? QColor(255, 255, 255, 26) : QColor(0, 0, 0, 20));
            painter.setPen(Qt::NoPen);
            painter.setBrush(bg);
            painter.drawRoundedRect(QRectF(1.0, 1.0, width() - 2.0, height() - 2.0), 4.0, 4.0);
        }
        const QColor stroke = dark
                                  ? (underMouse() ? QColor(QStringLiteral("#f3f3f3"))
                                                  : QColor(QStringLiteral("#9e9e9e")))
                                  : (underMouse() ? QColor(QStringLiteral("#242424"))
                                                  : QColor(QStringLiteral("#737373")));
        painter.setPen(QPen(stroke, 1.35, Qt::SolidLine, Qt::RoundCap));
        const qreal cx = width() * 0.5;
        const qreal cy = height() * 0.5;
        constexpr qreal r = 3.25;
        painter.drawLine(QPointF(cx - r, cy - r), QPointF(cx + r, cy + r));
        painter.drawLine(QPointF(cx + r, cy - r), QPointF(cx - r, cy + r));
    }
};

void attachGrayscaleTabCloseButton(DocumentTabs* owner, QTabBar* bar, int index) {
    if (!owner || !bar || index < 0 || index >= bar->count()) return;
    if (QWidget* existing = bar->tabButton(index, QTabBar::RightSide);
        existing && existing->objectName() == QLatin1String("tabCloseButton")) {
        return;
    }
    auto* btn = new TabCloseButton(bar);
    QObject::connect(btn, &QAbstractButton::clicked, owner, [owner, bar, btn]() {
        for (int i = 0; i < bar->count(); ++i) {
            if (bar->tabButton(i, QTabBar::RightSide) == btn) {
                emit owner->tabCloseRequested(i);
                return;
            }
        }
    });
    bar->setTabButton(index, QTabBar::RightSide, btn);
}

} // namespace

DocumentTabs::DocumentTabs(QTabBar* bar, QWidget* parent)
    : QStackedWidget(parent)
    , bar_(bar) {
    connect(bar_, &QTabBar::currentChanged, this, &QStackedWidget::setCurrentIndex);
    connect(this, &QStackedWidget::currentChanged, bar_, &QTabBar::setCurrentIndex);
    connect(bar_, &QTabBar::tabCloseRequested, this, &DocumentTabs::tabCloseRequested);
    connect(bar_, &QTabBar::tabMoved, this, &DocumentTabs::moveTab);
    connect(bar_, &QTabBar::tabBarClicked, this, [this](int index) {
        if (index >= 0) {
            setCurrentIndex(index);
            emit tabActivated(index);
        }
    });
}

void DocumentTabs::setTabsClosable(bool enabled) {
    bar_->setTabsClosable(enabled);
    if (enabled) {
        for (int i = 0; i < bar_->count(); ++i) {
            attachGrayscaleTabCloseButton(this, bar_, i);
        }
    }
}

void DocumentTabs::setMovable(bool enabled) {
    bar_->setMovable(enabled);
}

void DocumentTabs::setDocumentMode(bool enabled) {
    bar_->setDocumentMode(enabled);
}

int DocumentTabs::addTab(QWidget* widget, const QString& title) {
    return insertTab(count(), widget, title);
}

int DocumentTabs::insertTab(int index, QWidget* widget, const QString& title) {
    QWidget* previous = currentWidget();
    blockSignals(true);
    bar_->blockSignals(true);
    index = insertWidget(index, widget);
    bar_->insertTab(index, title);
    if (bar_->tabsClosable()) {
        attachGrayscaleTabCloseButton(this, bar_, index);
    }
    bar_->setCurrentIndex(currentIndex());
    bar_->blockSignals(false);
    blockSignals(false);
    if (previous != currentWidget()) {
        emit currentChanged(currentIndex());
    }
    return index;
}

void DocumentTabs::removeTab(int index) {
    QWidget* widget = this->widget(index);
    if (!widget) return;
    blockSignals(true);
    bar_->blockSignals(true);
    removeWidget(widget);
    widget->hide();
    bar_->removeTab(index);
    bar_->setCurrentIndex(currentIndex());
    bar_->blockSignals(false);
    blockSignals(false);
    emit currentChanged(currentIndex());
}

void DocumentTabs::moveTab(int source, int target) {
    QWidget* active = currentWidget();
    QWidget* w = widget(source);
    if (!w) return;
    blockSignals(true);
    removeWidget(w);
    insertWidget(target, w);
    setCurrentWidget(active);
    blockSignals(false);
    emit currentChanged(currentIndex());
}

QString DocumentTabs::tabText(int index) const {
    return bar_->tabText(index);
}

void DocumentTabs::setTabText(int index, const QString& text) {
    bar_->setTabText(index, text);
}

void DocumentTabs::setTabToolTip(int index, const QString& text) {
    bar_->setTabToolTip(index, text);
}

CaptionButton::CaptionButton(Kind kind, QWidget* captionParent, QWidget* parent)
    : QToolButton(parent)
    , kind_(kind)
    , captionParent_(captionParent) {
    setFixedSize(36, 28);
    setAttribute(Qt::WA_Hover, true);
}

void CaptionButton::setKind(Kind kind) {
    if (kind_ == kind) return;
    kind_ = kind;
    update();
}

void CaptionButton::paintEvent(QPaintEvent* event) {
    QToolButton::paintEvent(event);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QColor color = (kind_ == Kind::Close && underMouse())
                             ? QColor(QStringLiteral("#ffffff"))
                             : palette().color(QPalette::ButtonText);
    painter.setPen(QPen(color, 1.0));
    painter.translate(width() * 0.5 - 4.5, height() * 0.5 - 4.5);

    switch (kind_) {
    case Kind::Minimize:
        painter.drawLine(0, 5, 9, 5);
        break;
    case Kind::Close:
        painter.drawLine(0, 0, 9, 9);
        painter.drawLine(9, 0, 0, 9);
        break;
    case Kind::Restore: {
        painter.drawLine(QPointF(2, 2), QPointF(2, 0));
        painter.drawLine(QPointF(2, 0), QPointF(9, 0));
        painter.drawLine(QPointF(9, 0), QPointF(9, 7));
        painter.drawLine(QPointF(9, 7), QPointF(7, 7));
        painter.drawRect(QRectF(0, 2, 7, 7));
        break;
    }
    case Kind::Maximize:
        painter.drawRect(QRectF(0, 0, 9, 9));
        break;
    }
}

ResizeHandle::ResizeHandle(
    QWidget* ownerWindow, Qt::Edges edges, Qt::CursorShape cursor, QWidget* parent)
    : QWidget(parent ? parent : ownerWindow)
    , edges_(edges) {
    setObjectName(QStringLiteral("windowResizeHandle"));
    setAttribute(Qt::WA_NoSystemBackground, true);
    setAttribute(Qt::WA_NativeWindow, true);
    setFocusPolicy(Qt::NoFocus);
    setCursor(cursor);
}

void ResizeHandle::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && window()) {
        if (QWindow* handle = window()->windowHandle()) {
            if (handle->startSystemResize(edges_)) {
                event->accept();
                return;
            }
        }
    }
    QWidget::mousePressEvent(event);
}

WindowChrome::WindowChrome(QWidget* ownerWindow, QTabBar* tabBar, QWidget* parent)
    : QWidget(parent ? parent : ownerWindow)
    , owner_(ownerWindow)
    , bar_(tabBar) {
    setObjectName(QStringLiteral("windowChrome"));
    layout_ = new QVBoxLayout(this);
    layout_->setContentsMargins(0, 0, 0, 0);
    layout_->setSpacing(0);

    caption_ = new QWidget(this);
    caption_->setObjectName(QStringLiteral("windowCaption"));
    auto* row = new QHBoxLayout(caption_);
    row->setContentsMargins(8, 2, 0, 0);
    row->setSpacing(0);

    brand_ = new QToolButton(caption_);
    brand_->setObjectName(QStringLiteral("captionBrand"));
    const QString qaVer = qEnvironmentVariable("LEAFLET_QA_VERSION");
    brand_->setText(qaVer.isEmpty() ? QStringLiteral("Leaflet")
                                    : QStringLiteral("Leaflet [QA %1]").arg(qaVer));
    const QString ico = findAssetPath(QStringLiteral("assets/spdf.ico"));
    if (!ico.isEmpty()) {
        brand_->setIcon(QIcon(ico));
    }
    brand_->setIconSize(QSize(16, 16));
    brand_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    brand_->setToolTip(trKo("홈"));
    brand_->setAccessibleName(trKo("홈"));
    connect(brand_, &QToolButton::clicked, this, &WindowChrome::homeRequested);
    row->addWidget(brand_);

    bar_->setExpanding(false);
    bar_->setDrawBase(false);
    bar_->setElideMode(Qt::ElideMiddle);
    bar_->setUsesScrollButtons(true);
    bar_->setObjectName(QStringLiteral("captionTabs"));
    row->addWidget(bar_, 1);

    dragSpace_ = new QWidget(caption_);
    dragSpace_->setMinimumWidth(48);
    row->addWidget(dragSpace_);

    minimize_ = new CaptionButton(CaptionButton::Kind::Minimize, caption_, caption_);
    minimize_->setToolTip(trKo("최소화"));
    connect(minimize_, &QToolButton::clicked, owner_, &QWidget::showMinimized);

    maximize_ = new CaptionButton(CaptionButton::Kind::Maximize, caption_, caption_);
    maximize_->setToolTip(trKo("최대화"));
    connect(maximize_, &QToolButton::clicked, this, &WindowChrome::toggleMaximized);

    closeBtn_ = new CaptionButton(CaptionButton::Kind::Close, caption_, caption_);
    closeBtn_->setObjectName(QStringLiteral("captionClose"));
    closeBtn_->setToolTip(trKo("닫기"));
    connect(closeBtn_, &QToolButton::clicked, owner_, &QWidget::close);

    row->addWidget(minimize_);
    row->addWidget(maximize_);
    row->addWidget(closeBtn_);

    layout_->addWidget(caption_);

    captionDivider_ = new QWidget(this);
    captionDivider_->setObjectName(QStringLiteral("captionDivider"));
    captionDivider_->setFixedHeight(1);
    layout_->addWidget(captionDivider_);

    caption_->installEventFilter(this);
    dragSpace_->installEventFilter(this);
    bar_->installEventFilter(this);
    owner_->installEventFilter(this);

    const std::pair<Qt::Edges, Qt::CursorShape> specs[] = {
        {Qt::TopEdge, Qt::SizeVerCursor},
        {Qt::BottomEdge, Qt::SizeVerCursor},
        {Qt::LeftEdge, Qt::SizeHorCursor},
        {Qt::RightEdge, Qt::SizeHorCursor},
        {Qt::TopEdge | Qt::LeftEdge, Qt::SizeFDiagCursor},
        {Qt::TopEdge | Qt::RightEdge, Qt::SizeBDiagCursor},
        {Qt::BottomEdge | Qt::LeftEdge, Qt::SizeBDiagCursor},
        {Qt::BottomEdge | Qt::RightEdge, Qt::SizeFDiagCursor},
    };
    resizeHandles_.reserve(8);
    for (const auto& sp : specs) {
        resizeHandles_.append(new ResizeHandle(owner_, sp.first, sp.second, owner_));
    }
    syncResizeHandles();
}

void WindowChrome::toggleMaximized() {
    if (owner_->isMaximized()) {
        owner_->showNormal();
    } else {
        owner_->showMaximized();
    }
}

void WindowChrome::applyTheme(bool dark) {
    const int next = dark ? 1 : 0;
    if (darkState_ == next) return;
    darkState_ = next;

    const QString background = dark ? QStringLiteral("#20242b") : QStringLiteral("#e9edf2");
    const QString divider = dark ? QStringLiteral("#3b4048") : QStringLiteral("#c9ced6");
    const QString text = dark ? QStringLiteral("#f3f3f3") : QStringLiteral("#20242a");
    const QString muted = dark ? QStringLiteral("#c8ced7") : QStringLiteral("#52575f");
    const QString selected = dark ? QStringLiteral("#2d333d") : QStringLiteral("#f7f9fb");
    const QString hover = dark ? QStringLiteral("#343b46") : QStringLiteral("#dce1e7");
    const QString accent = dark ? QStringLiteral("#60b4ff") : QStringLiteral("#0f6cbd");

    caption_->setProperty("captionBackground", background);
    setStyleSheet(QStringLiteral(
        "QWidget#windowCaption { background: %1; }"
        "QWidget#captionDivider { background: %2; }"
        "QToolButton#captionBrand { color: %3; font-weight: 600; padding: 2px 10px 2px 6px; }"
        "QTabBar#captionTabs { background: transparent; }"
        "QTabBar#captionTabs::tab { min-width: 90px; max-width: 280px;"
        " min-height: 28px; font-weight: normal; color: %4; }"
        "QTabBar#captionTabs::tab:selected { background: %5;"
        " color: %3; border-bottom-color: %6; }"
        "QTabBar#captionTabs::tab:hover:!selected { background: %7; }"
        "QToolButton { border: 0; border-radius: 0; background: transparent; color: %3; }"
        "QToolButton:hover { background: %7; }"
        "QToolButton#captionClose:hover { background: #e45b60; }")
        .arg(background, divider, text, muted, selected, accent, hover));

    minimize_->update();
    maximize_->update();
    closeBtn_->update();
    for (int i = 0; i < bar_->count(); ++i) {
        if (QWidget* btn = bar_->tabButton(i, QTabBar::RightSide)) {
            btn->update();
        }
    }
    refreshCaption();
}

void WindowChrome::refreshCaption() {
    caption_->updateGeometry();
    caption_->update();
    bar_->updateGeometry();
    bar_->update();
    captionDivider_->update();
    if (menuBar_) {
        menuBar_->updateGeometry();
        menuBar_->update();
    }
    updateGeometry();
}

void WindowChrome::setMenuBar(QMenuBar* menuBar) {
    if (menuBar_ == menuBar) return;
    if (menuBar_) {
        layout_->removeWidget(menuBar_);
        menuBar_->hide();
        menuBar_->setParent(nullptr);
    }
    menuBar_ = menuBar;
    if (menuBar_) {
        menuBar_->setParent(this);
        layout_->addWidget(menuBar_);
        menuBar_->show();
    }
    updateGeometry();
}

void WindowChrome::syncResizeHandles() {
    if (resizeHandles_.size() != 8 || !owner_) return;
    const bool visible = owner_->isVisible() && !owner_->isMaximized() && !owner_->isFullScreen();
    const int w = owner_->width();
    const int h = owner_->height();
    constexpr int edge = 5;
    constexpr int topEdge = 2;
    const QRect bounds[] = {
        {edge, 0, std::max(0, w - 2 * edge), topEdge},
        {edge, h - edge, std::max(0, w - 2 * edge), edge},
        {0, topEdge, edge, std::max(0, h - topEdge - edge)},
        {w - edge, topEdge, edge, std::max(0, h - topEdge - edge)},
        {0, 0, edge, topEdge},
        {w - edge, 0, edge, topEdge},
        {0, h - edge, edge, edge},
        {w - edge, h - edge, edge, edge},
    };
    for (int i = 0; i < 8; ++i) {
        ResizeHandle* rh = resizeHandles_[i];
        rh->setGeometry(bounds[i]);
        rh->setVisible(visible);
        if (visible) rh->raise();
    }
}

bool WindowChrome::eventFilter(QObject* watched, QEvent* event) {
    if (watched == owner_) {
        switch (event->type()) {
        case QEvent::Show:
        case QEvent::Hide:
        case QEvent::Resize:
        case QEvent::LayoutRequest:
        case QEvent::WindowStateChange:
            syncResizeHandles();
            break;
        default:
            break;
        }
        if (event->type() == QEvent::WindowStateChange) {
            const bool maximized = owner_->isMaximized();
            maximize_->setKind(maximized ? CaptionButton::Kind::Restore : CaptionButton::Kind::Maximize);
            maximize_->setToolTip(maximized ? trKo("이전 크기로 복원") : trKo("최대화"));
        }
    }

    if (watched == caption_ || watched == dragSpace_ || watched == bar_) {
        const auto* mouse = (event->type() == QEvent::MouseButtonDblClick ||
                             event->type() == QEvent::MouseButtonPress)
                                ? static_cast<QMouseEvent*>(event)
                                : nullptr;
        const bool empty = (watched != bar_) || (mouse && bar_->tabAt(mouse->pos()) < 0);
        if (empty && mouse && mouse->button() == Qt::LeftButton) {
            if (event->type() == QEvent::MouseButtonDblClick) {
                toggleMaximized();
                return true;
            }
            if (event->type() == QEvent::MouseButtonPress) {
                if (QWindow* handle = owner_->windowHandle()) {
                    handle->startSystemMove();
                }
                return true;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

bool handleNativeFramelessEvent(
    QWidget* window, const QByteArray& eventType, void* message, qintptr* result) {
    if (!window || !message || !result || eventType != "windows_generic_MSG") {
        return false;
    }
    MSG* msg = static_cast<MSG*>(message);
    if (msg->message == WM_NCCALCSIZE) {
        if (msg->wParam == TRUE && msg->lParam != 0) {
            auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(msg->lParam);
            if (IsZoomed(msg->hwnd) && !window->isFullScreen()) {
                HMONITOR monitor = MonitorFromWindow(msg->hwnd, MONITOR_DEFAULTTONEAREST);
                MONITORINFO mi{};
                mi.cbSize = sizeof(mi);
                if (GetMonitorInfoW(monitor, &mi)) {
                    params->rgrc[0] = mi.rcWork;
                }
            }
        }
        *result = 0;
        return true;
    }
    if (window->isFullScreen()) {
        return false;
    }
    if (msg->message == WM_NCHITTEST && !window->isMaximized()) {
        RECT rect{};
        if (!GetWindowRect(msg->hwnd, &rect)) {
            return false;
        }
        const int x = GET_X_LPARAM(msg->lParam) - rect.left;
        const int y = GET_Y_LPARAM(msg->lParam) - rect.top;
        const int w = rect.right - rect.left;
        const int h = rect.bottom - rect.top;
        const int border = std::max(4, static_cast<int>(std::lround(5.0 * window->devicePixelRatioF())));
        const bool left = x < border;
        const bool right = x >= w - border;
        const bool top = y < border;
        const bool bottom = y >= h - border;
        int hit = 0;
        if (top) hit = left ? HTTOPLEFT : (right ? HTTOPRIGHT : HTTOP);
        else if (bottom) hit = left ? HTBOTTOMLEFT : (right ? HTBOTTOMRIGHT : HTBOTTOM);
        else if (left) hit = HTLEFT;
        else if (right) hit = HTRIGHT;
        if (hit != 0) {
            *result = hit;
            return true;
        }
    } else if (msg->message == WM_GETMINMAXINFO) {
        HMONITOR monitor = MonitorFromWindow(msg->hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (GetMonitorInfoW(monitor, &info)) {
            MINMAXINFO* bounds = reinterpret_cast<MINMAXINFO*>(msg->lParam);
            bounds->ptMaxPosition.x = info.rcWork.left - info.rcMonitor.left;
            bounds->ptMaxPosition.y = info.rcWork.top - info.rcMonitor.top;
            bounds->ptMaxSize.x = info.rcWork.right - info.rcWork.left;
            bounds->ptMaxSize.y = info.rcWork.bottom - info.rcWork.top;
            const qreal ratio = window->devicePixelRatioF();
            bounds->ptMinTrackSize.x = static_cast<LONG>(std::lround(window->minimumWidth() * ratio));
            bounds->ptMinTrackSize.y = static_cast<LONG>(std::lround(window->minimumHeight() * ratio));
            *result = 0;
            return true;
        }
    }
    return false;
}

void applyWindows11RoundedCorners(QWidget* window) {
    if (!window) return;
    const HWND hwnd = reinterpret_cast<HWND>(window->winId());
    if (!hwnd) return;
    const DWORD pref = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/, &pref, sizeof(pref));
}

void enableWindowsAeroSnapFrame(QWidget* window) {
    if (!window || window->isFullScreen() || ((window->windowFlags() & Qt::WindowType_Mask) == Qt::Tool)) return;
    const HWND hwnd = reinterpret_cast<HWND>(window->winId());
    if (!hwnd) return;
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    const LONG_PTR want = WS_THICKFRAME | WS_CAPTION | WS_SYSMENU | WS_MAXIMIZEBOX | WS_MINIMIZEBOX;
    if ((style & want) != want) {
        SetWindowLongPtrW(hwnd, GWL_STYLE, style | want);
        const MARGINS margins{0, 0, 0, 1};
        DwmExtendFrameIntoClientArea(hwnd, &margins);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
}

void disableWindowsAeroSnapFrame(QWidget* window) {
    if (!window || ((window->windowFlags() & Qt::WindowType_Mask) == Qt::Tool)) return;
    const HWND hwnd = reinterpret_cast<HWND>(window->winId());
    if (!hwnd) return;
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    const LONG_PTR strip = WS_THICKFRAME | WS_CAPTION | WS_SYSMENU | WS_MAXIMIZEBOX | WS_MINIMIZEBOX;
    if ((style & strip) != 0) {
        SetWindowLongPtrW(hwnd, GWL_STYLE, style & ~strip);
        const MARGINS margins{0, 0, 0, 0};
        DwmExtendFrameIntoClientArea(hwnd, &margins);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
}
