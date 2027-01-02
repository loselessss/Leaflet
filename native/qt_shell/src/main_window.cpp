#include "annotation_dialog.h"
#include "hwpx_editor_dialog.h"
#include "i18n.h"
#include "page_organizer_dialog.h"
#include "export_dialog.h"
#include "pdf_tools_dialogs.h"
#include "security_sanitize_dialogs.h"
#include "visual_diff_dialog.h"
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
#include "windows_share.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QColorDialog>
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
#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#endif
#include <QEventLoop>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QFontMetrics>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QStyle>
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
#include <QSlider>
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
#define LEAFLET_APP_VERSION "1.45.2"
#endif

namespace {

bool isSupportedDocument(const QString& path) {
    return path.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive) ||
           path.endsWith(QStringLiteral(".epub"), Qt::CaseInsensitive) ||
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

} // namespace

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
    enableWindowsAeroSnapFrame(this);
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

static bool hasOtherLeafletProcess() {
#ifdef _WIN32
    const DWORD selfPid = GetCurrentProcessId();
    const QString selfExe = QFileInfo(QCoreApplication::applicationFilePath()).fileName();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool foundOther = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID != selfPid &&
                QString::compare(QString::fromWCharArray(pe.szExeFile), selfExe, Qt::CaseInsensitive) == 0) {
                foundOther = true;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return foundOther;
#else
    return false;
#endif
}

bool MainWindow::confirmUnsavedBeforeClosing() {
    if (smokeMode_ || embeddedMode_ || !tabs_) return true;
    for (int i = 0; i < tabs_->count(); ++i) {
        auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(i));
        if (!tab) continue;
        if (tab->isEditing()) {
            tabs_->setCurrentIndex(i);
            showTabs();
            if (!tab->embeddedEditor()->requestClose(true)) {
                return false;
            }
            continue;
        }
        if (tab->hasUnsavedAnnotations()) {
            tabs_->setCurrentIndex(i);
            QMessageBox box(this);
            box.setIcon(QMessageBox::Question);
            box.setWindowTitle(trKo("저장하지 않은 주석"));
            box.setText(trKo("'%1'에 저장하지 않은 주석 변경 사항이 있습니다.\n저장할까요?")
                            .arg(QFileInfo(tab->displayPath()).fileName()));
            QPushButton* saveBtn = box.addButton(trKo("저장"), QMessageBox::AcceptRole);
            QPushButton* discardBtn = box.addButton(trKo("저장 안 함"), QMessageBox::DestructiveRole);
            QPushButton* cancelBtn = box.addButton(trKo("취소"), QMessageBox::RejectRole);
            box.setDefaultButton(saveBtn);
            box.setEscapeButton(cancelBtn);
            box.exec();
            if (box.clickedButton() == saveBtn) {
                if (!tab->saveReaderAnnotations()) {
                    return false;
                }
            } else if (box.clickedButton() != discardBtn) {
                return false;
            }
        }
    }
    for (int i = editorWindows_.size() - 1; i >= 0; --i) {
        if (EditorWindow* ew = editorWindows_.at(i).data()) {
            if (!ew->requestClose(true)) {
                return false;
            }
        }
    }
    return true;
}

void MainWindow::closeEvent(QCloseEvent* event) {
    QVector<QPointer<EditorWindow>> confirmedEditors;
    if (!smokeMode_ && !embeddedMode_ && tabs_) {
        for (int i = 0; i < tabs_->count(); ++i) {
            auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(i));
            if (!tab) continue;
            if (tab->isEditing()) {
                tabs_->setCurrentIndex(i);
                showTabs();
                if (!tab->embeddedEditor()->requestClose(true)) {
                    event->ignore();
                    return;
                }
                confirmedEditors.append(tab->embeddedEditor());
                continue;
            }
            if (tab->hasUnsavedAnnotations()) {
                tabs_->setCurrentIndex(i);
                QMessageBox box(this);
                box.setIcon(QMessageBox::Question);
                box.setWindowTitle(trKo("저장하지 않은 주석"));
                box.setText(trKo("'%1'에 저장하지 않은 주석 변경 사항이 있습니다.\n저장할까요?")
                                .arg(QFileInfo(tab->displayPath()).fileName()));
                QPushButton* saveBtn = box.addButton(trKo("저장"), QMessageBox::AcceptRole);
                QPushButton* discardBtn = box.addButton(trKo("저장 안 함"), QMessageBox::DestructiveRole);
                QPushButton* cancelBtn = box.addButton(trKo("취소"), QMessageBox::RejectRole);
                box.setDefaultButton(saveBtn);
                box.setEscapeButton(cancelBtn);
                box.exec();
                if (box.clickedButton() == saveBtn) {
                    if (!tab->saveReaderAnnotations()) {
                        event->ignore();
                        return;
                    }
                } else if (box.clickedButton() != discardBtn) {
                    event->ignore();
                    return;
                }
            }
        }
    }
    for (int i = editorWindows_.size() - 1; i >= 0; --i) {
        if (EditorWindow* ew = editorWindows_.at(i).data()) {
            if (!ew->requestClose(true)) {
                event->ignore();
                return;
            }
            confirmedEditors.append(ew);
        }
    }
    for (const auto& ew : confirmedEditors) {
        if (ew) ew->finalizeClose();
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
            if (otherWindows == 0 && !hasOtherLeafletProcess()) {
                settings_.writeUpdateSession(state);
                if (!backgroundUpdater_->installOnClose(isMsixPackagedShell())) {
                    settings_.takeUpdateSession();
                }
            }
        }
        if (backgroundUpdater_) {
            backgroundUpdater_->cancel();
        }
        state.cleanShutdown = true;
        if (settings_.sessionRestoreMode() == QStringLiteral("off")) {
            state.tabs.clear();
            state.activeIndex = -1;
        }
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
        if (!presentationActive_ && !isFullScreen() && !isMinimized()) {
            QTimer::singleShot(0, this, [this]() {
                if (!presentationActive_ && !isFullScreen() && !isMinimized()) {
                    enableWindowsAeroSnapFrame(this);
                }
            });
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
        if (msg && msg->message == 0x02E0 /* WM_DPICHANGED */) {
            QTimer::singleShot(0, this, [this]() {
                if (auto* tab = currentTab()) {
                    tab->canvas()->update();
                }
            });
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
                tabDragWidget_ = (tabDragIndex_ >= 0 && tabs_)
                                     ? qobject_cast<ReaderTab*>(tabs_->widget(tabDragIndex_))
                                     : nullptr;
                tabDragStartPos_ = me->pos();
                tabDragActive_ = (tabDragIndex_ >= 0);
            }
        } else if (event->type() == QEvent::MouseButtonRelease && tabDragActive_) {
            auto* me = static_cast<QMouseEvent*>(event);
            const int idx = tabDragWidget_ ? tabs_->indexOf(tabDragWidget_) : -1;
            const int dy = std::abs(me->pos().y() - tabDragStartPos_.y());
            tabDragActive_ = false;
            tabDragIndex_ = -1;
            tabDragWidget_.clear();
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
    reopenTabAct_ = new QAction(fluentIcon(QStringLiteral("undo")), trKo("닫은 탭 다시 열기"), this);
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
    openAct_->setToolTip(trKo("열기... (Ctrl+O)"));
    connect(openAct_, &QAction::triggered, this, &MainWindow::onOpenDialog);

    auto* newTabSc = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_T), this);
    newTabSc->setContext(Qt::WindowShortcut);
    connect(newTabSc, &QShortcut::activated, this, &MainWindow::onOpenDialog);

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
    printAct_->setToolTip(trKo("인쇄... (Ctrl+P)"));
    connect(printAct_, &QAction::triggered, this, &MainWindow::printCurrentDocument);

    shareAct_ = new QAction(fluentIcon(QStringLiteral("share")), trKo("공유..."), this);
    shareAct_->setToolTip(trKo("Windows 공유 창으로 문서 공유"));
    connect(shareAct_, &QAction::triggered, this, &MainWindow::shareCurrentDocument);

    openEditorAct_ = new QAction(fluentIcon(QStringLiteral("magic_wand")), trKo("편집 창에서 열기"), this);
    openEditorAct_->setVisible(!QCoreApplication::arguments().contains("--read-only"));
    openEditorAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_E));
    openEditorAct_->setShortcutContext(Qt::WindowShortcut);
    openEditorAct_->setToolTip(trKo("PDF 편집 작업 공간에서 문서를 편집합니다 (Ctrl+E)"));
    connect(openEditorAct_, &QAction::triggered, this, [this]() {
        const QString docPath = (stack_->currentWidget() == tabs_ && currentTab())
                                    ? currentTab()->displayPath()
                                    : QString();
        openEditor(docPath);
    });

    homeAct_ = new QAction(fluentIcon(QStringLiteral("home")), trKo("홈 화면"), this);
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

    preferencesAct_ = new QAction(fluentIcon(QStringLiteral("settings")), trKo("환경설정..."), this);
    preferencesAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Comma));
    preferencesAct_->setShortcutContext(Qt::WindowShortcut);
    preferencesAct_->setToolTip(trKo("환경설정 (Ctrl+,)"));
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
            if (presentationActive_) togglePresentationMode();
            showTabs();
            tabs_->setCurrentIndex((tabs_->currentIndex() + 1) % tabs_->count());
        }
    });
    auto prevTabSlot = [this]() {
        if (tabs_ && tabs_->count() > 1) {
            if (presentationActive_) togglePresentationMode();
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

    copyReadingOrderAct_ = new QAction(fluentIcon(QStringLiteral("copy")), trKo("읽기 순서로 복사"), this);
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
    annotSaveAsAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_S));
    annotSaveAsAct_->setShortcutContext(Qt::WindowShortcut);
    connect(annotSaveAsAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            if (tab->isHwpx()) tab->exportHancomPdf();
            else if (tab->isEpub()) tab->exportEpubToPdf();
            else tab->saveReaderAnnotationsAs();
        }
    });

    exportAct_ = new QAction(fluentIcon(QStringLiteral("download")), trKo("내보내기..."), this);
    exportAct_->setToolTip(trKo("선택한 페이지를 이미지, 텍스트 또는 포함된 원본 이미지로 내보내기"));
    connect(exportAct_, &QAction::triggered, this, [this]() {
        auto* tab = currentTab();
        if (!tab || !tab->canvas() || !tab->canvas()->hasDocument()) return;
        showExportDialog(
            this,
            tab->renderPdfPath(),
            tab->canvas()->pageCount(),
            tab->canvas()->currentPage(),
            darkTheme_,
            QFileInfo(tab->displayPath()).fileName());
    });

    highlightAct_ = new QAction(fluentIcon(QStringLiteral("notes")), trKo("선택 영역 하이라이트"), this);
    highlightAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_H));
    highlightAct_->setShortcutContext(Qt::WindowShortcut);
    connect(highlightAct_, &QAction::triggered, this, [this]() {
        annotActiveStyleKind_ = QStringLiteral("highlight");
        if (auto* tab = currentTab()) {
            tab->highlightSelection();
        }
        syncAnnotRibbonBar();
    });

    highlightNoteAct_ = new QAction(fluentIcon(QStringLiteral("notes")), trKo("하이라이트 + 메모 추가..."), this);
    highlightNoteAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_H));
    highlightNoteAct_->setShortcutContext(Qt::WindowShortcut);
    connect(highlightNoteAct_, &QAction::triggered, this, [this]() {
        annotActiveStyleKind_ = QStringLiteral("highlight");
        if (auto* tab = currentTab()) {
            tab->highlightSelectionWithNote();
        }
        syncAnnotRibbonBar();
    });

    underlineAct_ = new QAction(fluentIcon(QStringLiteral("underline")), trKo("선택 영역 밑줄"), this);
    connect(underlineAct_, &QAction::triggered, this, [this]() {
        annotActiveStyleKind_ = QStringLiteral("underline");
        if (auto* tab = currentTab()) tab->underlineSelection();
        syncAnnotRibbonBar();
    });

    strikeoutAct_ = new QAction(fluentIcon(QStringLiteral("strikeout")), trKo("선택 영역 취소선"), this);
    connect(strikeoutAct_, &QAction::triggered, this, [this]() {
        annotActiveStyleKind_ = QStringLiteral("strikeout");
        if (auto* tab = currentTab()) tab->strikeoutSelection();
        syncAnnotRibbonBar();
    });

    annotRectAct_ = new QAction(fluentIcon(QStringLiteral("rectangle")), trKo("사각형 주석"), this);
    connect(annotRectAct_, &QAction::triggered, this, [this]() {
        annotActiveStyleKind_ = QStringLiteral("square");
        if (auto* tab = currentTab()) tab->startAnnotDrawMode(Dx12Canvas::EditOverlayMode::DrawAnnotRect);
        syncAnnotRibbonBar();
    });

    annotArrowAct_ = new QAction(fluentIcon(QStringLiteral("arrow")), trKo("화살표 주석"), this);
    connect(annotArrowAct_, &QAction::triggered, this, [this]() {
        annotActiveStyleKind_ = QStringLiteral("line");
        if (auto* tab = currentTab()) tab->startAnnotDrawMode(Dx12Canvas::EditOverlayMode::DrawAnnotArrow);
        syncAnnotRibbonBar();
    });

    annotInkAct_ = new QAction(fluentIcon(QStringLiteral("ink")), trKo("자유 필기 (잉크)"), this);
    connect(annotInkAct_, &QAction::triggered, this, [this]() {
        annotActiveStyleKind_ = QStringLiteral("ink");
        if (auto* tab = currentTab()) tab->startAnnotDrawMode(Dx12Canvas::EditOverlayMode::DrawAnnotInk);
        syncAnnotRibbonBar();
    });

    exportAnnotsAct_ = new QAction(fluentIcon(QStringLiteral("download")), trKo("주석 요약 내보내기..."), this);
    connect(exportAnnotsAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) tab->exportAnnotationsSummary();
    });

    noteAct_ = new QAction(fluentIcon(QStringLiteral("notes")), trKo("메모 추가"), this);
    noteAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_M));
    noteAct_->setShortcutContext(Qt::WindowShortcut);
    connect(noteAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->startNotePlacement();
        }
    });

    signStampAct_ = new QAction(fluentIcon(QStringLiteral("signature")), trKo("서명/도장 삽입..."), this);
    signStampAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_S));
    signStampAct_->setShortcutContext(Qt::WindowShortcut);
    connect(signStampAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->startSignaturePlacement();
        }
    });

    formHighlightAct_ = new QAction(fluentIcon(QStringLiteral("form_field")), trKo("양식 필드 강조"), this);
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

    addBookmarkAct_ = new QAction(fluentIcon(QStringLiteral("notes")), trKo("책갈피 추가..."), this);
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
    searchAct_->setToolTip(trKo("찾기... (Ctrl+F)"));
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
    rotateCcwAct_->setToolTip(trKo("현재 페이지 보기만 반시계 방향으로 회전합니다 (PDF 파일은 수정하지 않음)"));
    connect(rotateCcwAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->canvas()->rotateViewCcw();
            tab->syncSearchHitRotation();
        }
    });

    rotateCwAct_ = new QAction(fluentIcon(QStringLiteral("rotate_cw")), trKo("오른쪽으로 회전"), this);
    rotateCwAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_BracketRight));
    rotateCwAct_->setShortcutContext(Qt::WindowShortcut);
    rotateCwAct_->setToolTip(trKo("현재 페이지 보기만 시계 방향으로 회전합니다 (PDF 파일은 수정하지 않음)"));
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
    zoomInAct_->setToolTip(trKo("확대 (Ctrl+=)"));
    connect(zoomInAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->canvas()->setZoom(tab->canvas()->zoom() * 1.25);
        }
    });

    zoomOutAct_ = new QAction(fluentIcon(QStringLiteral("zoom_out")), trKo("축소"), this);
    zoomOutAct_->setShortcuts({QKeySequence::ZoomOut, QKeySequence(Qt::CTRL | Qt::Key_Minus)});
    zoomOutAct_->setShortcutContext(Qt::WindowShortcut);
    zoomOutAct_->setToolTip(trKo("축소 (Ctrl+-)"));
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
    fitWidthAct_->setToolTip(trKo("폭 맞춤 (Ctrl+0)"));
    connect(fitWidthAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->canvas()->fitWidth();
        }
    });

    fitPageAct_ = new QAction(fluentIcon(QStringLiteral("fit_page")), trKo("쪽 맞춤"), this);
    fitPageAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_9));
    fitPageAct_->setShortcutContext(Qt::WindowShortcut);
    fitPageAct_->setToolTip(trKo("쪽 맞춤 (Ctrl+9)"));
    connect(fitPageAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->canvas()->fitPage();
        }
    });

    actualSizeAct_ = new QAction(fluentIcon(QStringLiteral("actual_size")), trKo("실제 크기 (100%)"), this);
    actualSizeAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_1));
    actualSizeAct_->setShortcutContext(Qt::WindowShortcut);
    actualSizeAct_->setToolTip(trKo("실제 크기 100% (Ctrl+1)"));
    connect(actualSizeAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            tab->canvas()->actualSize();
        }
    });

    twoPageAct_ = new QAction(fluentIcon(QStringLiteral("two_page")), trKo("두 장 보기"), this);
    twoPageAct_->setCheckable(true);
    twoPageAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_2));
    twoPageAct_->setShortcutContext(Qt::WindowShortcut);
    twoPageAct_->setToolTip(trKo("두 장 보기 (Ctrl+Shift+2)"));
    connect(twoPageAct_, &QAction::toggled, this, [this](bool on) {
        if (auto* tab = currentTab()) {
            tab->canvas()->setTwoPageMode(on);
        }
    });

    scrollModeRibbonAct_ = new QAction(
        fluentIcon(QStringLiteral("scroll_continuous")), trKo("페이지 넘김 방식"), this);
    scrollModeRibbonAct_->setCheckable(true);
    connect(scrollModeRibbonAct_, &QAction::triggered, this, [this]() {
        const bool isSingle = (settings_.pageScrollMode() == QStringLiteral("single"));
        selectPageScrollMode(isSingle ? QStringLiteral("continuous") : QStringLiteral("single"));
    });

    sidebarCycleAct_ = new QAction(fluentIcon(QStringLiteral("sidebar_left")), trKo("왼쪽 패널 전환"), this);
    sidebarCycleAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_B));
    sidebarCycleAct_->setShortcutContext(Qt::WindowShortcut);
    connect(sidebarCycleAct_, &QAction::triggered, this, &MainWindow::cycleSidebarMode);

    rulersAct_ = new QAction(fluentIcon(QStringLiteral("ruler")), trKo("실제 크기 눈금자 (mm)"), this);
    rulersAct_->setObjectName(QStringLiteral("rulersToggleAction"));
    rulersAct_->setCheckable(true);
    rulersAct_->setChecked(settings_.showRulers());
    rulersAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_R));
    rulersAct_->setShortcutContext(Qt::WindowShortcut);
    rulersAct_->setToolTip(trKo("실제 크기 눈금자 (mm) (Ctrl+R)"));
    connect(rulersAct_, &QAction::toggled, this, [this](bool on) {
        if (!smokeMode_) settings_.setShowRulers(on);
        if (tabs_) {
            for (int i = 0; i < tabs_->count(); ++i) {
                if (auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(i))) {
                    tab->setRulersVisible(on);
                }
            }
        }
        for (int i = editorWindows_.size() - 1; i >= 0; --i) {
            if (auto* ed = editorWindows_.at(i).data()) {
                ed->setRulersVisible(on);
            } else {
                editorWindows_.removeAt(i);
            }
        }
    });

    gridAct_ = new QAction(fluentIcon(QStringLiteral("grid")), trKo("실제 크기 눈금선 (mm)"), this);
    gridAct_->setObjectName(QStringLiteral("gridToggleAction"));
    gridAct_->setCheckable(true);
    gridAct_->setChecked(settings_.showGrid());
    gridAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Apostrophe));
    gridAct_->setShortcutContext(Qt::WindowShortcut);
    gridAct_->setToolTip(trKo("실제 크기 눈금선 (mm) (Ctrl+')"));
    connect(gridAct_, &QAction::toggled, this, [this](bool on) {
        if (!smokeMode_) settings_.setShowGrid(on);
        if (tabs_) {
            for (int i = 0; i < tabs_->count(); ++i) {
                if (auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(i))) {
                    tab->setGridVisible(on);
                }
            }
        }
        for (int i = editorWindows_.size() - 1; i >= 0; --i) {
            if (auto* ed = editorWindows_.at(i).data()) {
                ed->setGridVisible(on);
            } else {
                editorWindows_.removeAt(i);
            }
        }
    });

    presentationAct_ = new QAction(fluentIcon(QStringLiteral("presentation")), trKo("프레젠테이션 모드"), this);
    presentationAct_->setCheckable(true);
    presentationAct_->setShortcut(QKeySequence(Qt::Key_F5));
    presentationAct_->setShortcutContext(Qt::WindowShortcut);
    presentationAct_->setToolTip(trKo("프레젠테이션 모드 (F5)"));
    connect(presentationAct_, &QAction::triggered, this, &MainWindow::togglePresentationMode);
    addAction(presentationAct_);

    fullAct_ = new QAction(fluentIcon(QStringLiteral("fullscreen")), trKo("전체화면"), this);
    fullAct_->setCheckable(true);
    fullAct_->setShortcut(QKeySequence(Qt::Key_F11));
    fullAct_->setShortcutContext(Qt::WindowShortcut);
    fullAct_->setToolTip(trKo("전체화면 (F11)"));
    connect(fullAct_, &QAction::triggered, this, &MainWindow::toggleFullScreenMode);
    addAction(fullAct_);

    nextAct_ = new QAction(fluentIcon(QStringLiteral("chevron_down")), trKo("다음 페이지"), this);
    connect(nextAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) {
            const int step = tab->canvas()->isTwoPageMode() ? 2 : 1;
            tab->goToPageWithHistory(tab->canvas()->currentPage() + step);
        }
    });

    gotoPageAct_ = new QAction(fluentIcon(QStringLiteral("pages")), trKo("페이지로 이동..."), this);
    gotoPageAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_G));
    gotoPageAct_->setShortcutContext(Qt::WindowShortcut);
    gotoPageAct_->setToolTip(trKo("페이지 번호를 입력해 바로 이동합니다 (Ctrl+G)"));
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

    helpAct_ = new QAction(fluentIcon(QStringLiteral("help")), trKo("사용법"), this);
    helpAct_->setShortcut(QKeySequence(Qt::Key_F1));
    helpAct_->setShortcutContext(Qt::WindowShortcut);
    connect(helpAct_, &QAction::triggered, this, &MainWindow::showHelpDialog);

    licenseAct_ = new QAction(fluentIcon(QStringLiteral("license")), trKo("오픈소스 라이선스..."), this);
    connect(licenseAct_, &QAction::triggered, this, &MainWindow::showLicensesDialog);

    checkUpdateAct_ = new QAction(fluentIcon(QStringLiteral("update")), trKo("업데이트 확인..."), this);
    checkUpdateAct_->setVisible(!embeddedMode_ && !isMsixPackagedShell());
    connect(checkUpdateAct_, &QAction::triggered, this, [this]() { checkForUpdates(false); });

    aboutAct_ = new QAction(fluentIcon(QStringLiteral("info")), trKo("Leaflet 정보..."), this);
    connect(aboutAct_, &QAction::triggered, this, [this]() {
        QMessageBox::about(
            this,
            trKo("Leaflet 정보"),
            trKo(
                "<h3>Leaflet v%1</h3>"
                "<p>PDF 리더 · 편집기</p>"
                "<p>제작자: loselessss (<a href='mailto:loseless@naver.com'>loseless@naver.com</a>)</p>"
                "<p>GitHub: <a href='https://github.com/loselessss/Leaflet'>https://github.com/loselessss/Leaflet</a></p>"
            ).arg(QStringLiteral(LEAFLET_APP_VERSION))
        );
    });

    buildMenus();

    // Reader command bar layout (use dedicated QToolButtons so hiding a ribbon button
    // never hides the shared QAction in the menu bar or disables its shortcut).
    ribbonSlots_.clear();
    auto addRibbonAction = [this](const QString& id, const QString& label,
                                  const QString& iconName, QAction* act) {
        auto* btn = new QToolButton(commandBar_);
        btn->setDefaultAction(act);
        btn->setToolButtonStyle(Qt::ToolButtonIconOnly);
        btn->setIconSize(QSize(20, 20));
        btn->setAutoRaise(true);
        QAction* tbAct = commandBar_->addWidget(btn);
        ribbonSlots_.append(RibbonSlot{id, label, tbAct, act, iconName, false});
    };
    auto addRibbonWidget = [this](const QString& id, const QString& label,
                                  const QString& iconName, QWidget* w) {
        QAction* tbAct = commandBar_->addWidget(w);
        ribbonSlots_.append(RibbonSlot{id, label, tbAct, nullptr, iconName, false});
    };
    auto addRibbonSep = [this]() {
        QAction* sep = commandBar_->addSeparator();
        ribbonSlots_.append(RibbonSlot{QString(), QString(), sep, nullptr, QString(), true});
    };

    addRibbonAction(QStringLiteral("open"), trKo("파일 열기"), QStringLiteral("folder"), openAct_);
    addRibbonAction(QStringLiteral("print"), trKo("인쇄"), QStringLiteral("print"), printAct_);
    addRibbonAction(QStringLiteral("share"), trKo("공유"), QStringLiteral("share"), shareAct_);

    themeRibbonBtn_ = new QToolButton(commandBar_);
    themeRibbonBtn_->setObjectName(QStringLiteral("themeRibbonButton"));
    themeRibbonBtn_->setText(trKo("다크 모드"));
    themeRibbonBtn_->setAccessibleName(trKo("다크 모드"));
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
    addRibbonWidget(QStringLiteral("theme"), trKo("다크 모드"), QStringLiteral("moon"), themeRibbonBtn_);

    addRibbonSep();
    addRibbonAction(QStringLiteral("hand"), trKo("손 도구"), QStringLiteral("hand"), handAct_);
    addRibbonAction(QStringLiteral("select"), trKo("텍스트 선택"), QStringLiteral("text_select"), selectToolAct_);
    addRibbonSep();
    addRibbonAction(QStringLiteral("rotate_ccw"), trKo("왼쪽으로 회전"), QStringLiteral("rotate_ccw"), rotateCcwAct_);
    addRibbonAction(QStringLiteral("rotate_cw"), trKo("오른쪽으로 회전"), QStringLiteral("rotate_cw"), rotateCwAct_);
    addRibbonAction(QStringLiteral("search"), trKo("문서 내 찾기"), QStringLiteral("search"), searchAct_);

    annotRibbonBtn_ = new QToolButton(commandBar_);
    annotRibbonBtn_->setObjectName(QStringLiteral("annotRibbonButton"));
    annotRibbonBtn_->setText(trKo("주석 도구"));
    annotRibbonBtn_->setAccessibleName(trKo("주석 도구"));
    annotRibbonBtn_->setToolTip(trKo("주석 도구 리본 펼치기 / 접기"));
    annotRibbonBtn_->setCheckable(true);
    annotRibbonBtn_->setIconSize(QSize(28, 20));
    annotRibbonBtn_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    connect(annotRibbonBtn_, &QToolButton::clicked, this, [this](bool checked) {
        annotRibbonUserExpanded_ = checked;
        if (!checked) {
            annotRibbonAutoExpanded_ = false;
            if (auto* tab = currentTab()) {
                const auto m = tab->activeAnnotDrawMode();
                if (m == Dx12Canvas::EditOverlayMode::DrawAnnotRect ||
                    m == Dx12Canvas::EditOverlayMode::DrawAnnotArrow ||
                    m == Dx12Canvas::EditOverlayMode::DrawAnnotInk) {
                    tab->canvas()->setEditOverlayMode(Dx12Canvas::EditOverlayMode::None);
                }
                tab->canvas()->clearSelectedAnnotation();
            }
        }
        syncAnnotRibbonBar();
    });
    addRibbonWidget(QStringLiteral("annotations"), trKo("주석 추가"), QStringLiteral("annotate"), annotRibbonBtn_);

    addRibbonSep();
    addRibbonAction(QStringLiteral("favorite"), trKo("즐겨찾기"), QStringLiteral("star"), favAct_);
    addRibbonSep();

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
    addRibbonWidget(QStringLiteral("sidebar"), trKo("왼쪽 패널"), QStringLiteral("sidebar_left"), sidebarRibbonBtn_);

    addRibbonAction(QStringLiteral("zoom_in"), trKo("확대"), QStringLiteral("zoom_in"), zoomInAct_);
    addRibbonAction(QStringLiteral("zoom_out"), trKo("축소"), QStringLiteral("zoom_out"), zoomOutAct_);
    addRibbonAction(QStringLiteral("fit_width"), trKo("폭 맞춤"), QStringLiteral("fit_width"), fitWidthAct_);
    addRibbonAction(QStringLiteral("fit_page"), trKo("쪽 맞춤"), QStringLiteral("fit_page"), fitPageAct_);
    addRibbonAction(QStringLiteral("two_page"), trKo("두 쪽 보기"), QStringLiteral("two_page"), twoPageAct_);
    addRibbonAction(QStringLiteral("scroll_mode"), trKo("스크롤 방식"), QStringLiteral("scroll_continuous"), scrollModeRibbonAct_);
    addRibbonAction(QStringLiteral("rulers"), trKo("실제 크기 눈금자 (mm)"), QStringLiteral("ruler"), rulersAct_);
    addRibbonAction(QStringLiteral("grid"), trKo("실제 크기 눈금선 (mm)"), QStringLiteral("grid"), gridAct_);
    addRibbonSep();
    addRibbonAction(QStringLiteral("presentation"), trKo("프레젠테이션"), QStringLiteral("presentation"), presentationAct_);
    addRibbonAction(QStringLiteral("fullscreen"), trKo("전체 화면"), QStringLiteral("fullscreen"), fullAct_);
    addRibbonSep();
    addRibbonAction(QStringLiteral("editor"), trKo("PDF 편집"), QStringLiteral("edit_text"), openEditorAct_);

    hiddenRibbonItems_.clear();
    for (const QString& hid : settings_.hiddenRibbonItems()) {
        hiddenRibbonItems_.insert(hid);
    }
    if (ribbonMenu_) {
        ribbonToggleActs_.clear();
        ribbonMenu_->addAction(commandBarToggleAct_);
        ribbonMenu_->addSeparator();
        for (const RibbonSlot& slot : ribbonSlots_) {
            if (slot.isSeparator) continue;
            QAction* toggle = ribbonMenu_->addAction(fluentIcon(slot.iconName), slot.label);
            toggle->setCheckable(true);
            toggle->setChecked(!hiddenRibbonItems_.contains(slot.id));
            const QString id = slot.id;
            connect(toggle, &QAction::toggled, this, [this, id](bool visible) {
                if (visible) hiddenRibbonItems_.remove(id);
                else hiddenRibbonItems_.insert(id);
                if (!smokeMode_) {
                    settings_.setHiddenRibbonItems(hiddenRibbonItems_.values());
                }
                applyRibbonVisibility();
            });
            ribbonToggleActs_.insert(id, toggle);
        }
        ribbonMenu_->addSeparator();
        QAction* resetRibbonAct = ribbonMenu_->addAction(fluentIcon(QStringLiteral("refresh")), trKo("모두 표시 (기본값)"));
        connect(resetRibbonAct, &QAction::triggered, this, [this]() {
            hiddenRibbonItems_.clear();
            commandBarUserHidden_ = false;
            if (!smokeMode_) {
                settings_.setHiddenRibbonItems({});
            }
            for (auto it = ribbonToggleActs_.cbegin(); it != ribbonToggleActs_.cend(); ++it) {
                it.value()->blockSignals(true);
                it.value()->setChecked(true);
                it.value()->blockSignals(false);
            }
            applyRibbonVisibility();
            syncToolbar();
        });
        connect(ribbonMenu_, &QMenu::aboutToShow, this, [this]() {
            if (commandBarToggleAct_) {
                commandBarToggleAct_->blockSignals(true);
                commandBarToggleAct_->setChecked(!commandBarUserHidden_);
                commandBarToggleAct_->blockSignals(false);
            }
            for (auto it = ribbonToggleActs_.cbegin(); it != ribbonToggleActs_.cend(); ++it) {
                it.value()->blockSignals(true);
                it.value()->setChecked(!hiddenRibbonItems_.contains(it.key()));
                it.value()->blockSignals(false);
            }
        });
    }
    applyRibbonVisibility();

    // Fixed 2nd ribbon row for annotation tools & style customization.
    addToolBarBreak(Qt::TopToolBarArea);
    annotRibbonBar_ = addToolBar(trKo("주석 도구 모음"));
    annotRibbonBar_->setObjectName(QStringLiteral("annot_ribbon_bar"));
    annotRibbonBar_->setMovable(false);
    annotRibbonBar_->setFloatable(false);
    annotRibbonBar_->setIconSize(QSize(16, 16));
    annotRibbonBar_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    annotRibbonBar_->setContextMenuPolicy(Qt::PreventContextMenu);
    annotRibbonBar_->toggleViewAction()->setVisible(false);
    annotRibbonBar_->setFixedHeight(36);
    annotRibbonBar_->setVisible(false);

    auto addAnnotBarActionBtn = [this](QAction* act, const QString& tip) -> QToolButton* {
        auto* btn = new QToolButton(annotRibbonBar_);
        btn->setDefaultAction(act);
        btn->setToolTip(tip);
        btn->setIconSize(QSize(16, 16));
        btn->setToolButtonStyle(Qt::ToolButtonIconOnly);
        btn->setAutoRaise(true);
        annotRibbonBar_->addWidget(btn);
        return btn;
    };
    addAnnotBarActionBtn(highlightAct_, trKo("선택 영역 하이라이트 (Ctrl+H)"));
    addAnnotBarActionBtn(highlightNoteAct_, trKo("하이라이트 + 메모 추가 (Ctrl+Shift+H)"));
    addAnnotBarActionBtn(underlineAct_, trKo("선택 영역 밑줄"));
    addAnnotBarActionBtn(strikeoutAct_, trKo("선택 영역 취소선"));
    addAnnotBarActionBtn(noteAct_, trKo("메모 추가 (Ctrl+M)"));
    annotRibbonBar_->addSeparator();

    auto makeDrawToggleBtn = [this](QAction* act, const QString& tip) -> QToolButton* {
        auto* btn = new QToolButton(annotRibbonBar_);
        btn->setIcon(act->icon());
        btn->setText(act->text());
        btn->setToolTip(tip);
        btn->setCheckable(true);
        btn->setIconSize(QSize(16, 16));
        btn->setToolButtonStyle(Qt::ToolButtonIconOnly);
        btn->setAutoRaise(true);
        connect(btn, &QToolButton::clicked, act, &QAction::trigger);
        annotRibbonBar_->addWidget(btn);
        return btn;
    };
    annotRectBarBtn_ = makeDrawToggleBtn(annotRectAct_, trKo("사각형 주석"));
    annotArrowBarBtn_ = makeDrawToggleBtn(annotArrowAct_, trKo("화살표 주석"));
    annotInkBarBtn_ = makeDrawToggleBtn(annotInkAct_, trKo("자유 필기 (잉크)"));
    annotRibbonBar_->addSeparator();

    annotStyleBadge_ = new QLabel(trKo("화살표"), annotRibbonBar_);
    annotStyleBadge_->setObjectName(QStringLiteral("annotStyleBadge"));
    annotStyleBadge_->setAlignment(Qt::AlignCenter);
    annotRibbonBar_->addWidget(annotStyleBadge_);

    annotPresetColors_ = {
        QStringLiteral("#facc15"),
        QStringLiteral("#22c55e"),
        QStringLiteral("#38bdf8"),
        QStringLiteral("#f472b6"),
        QStringLiteral("#ef4444"),
        QStringLiteral("#2563eb"),
    };
    const QStringList presetNames = {
        trKo("노랑"), trKo("초록"), trKo("하늘"), trKo("분홍"), trKo("빨강"), trKo("파랑"),
    };
    for (int i = 0; i < annotPresetColors_.size(); ++i) {
        const QString hex = annotPresetColors_[i];
        auto* sw = new QToolButton(annotRibbonBar_);
        sw->setFixedSize(22, 22);
        sw->setToolTip(presetNames.value(i));
        sw->setCheckable(true);
        sw->setProperty("annotHex", hex);
        connect(sw, &QToolButton::clicked, this, [this, hex]() {
            applyAnnotStyleChange(QColor(hex), 0.0, 0.0, true, false, false);
        });
        annotRibbonBar_->addWidget(sw);
        annotColorBtns_.append(sw);
    }
    annotCustomColorBtn_ = new QToolButton(annotRibbonBar_);
    annotCustomColorBtn_->setText(QStringLiteral("+"));
    annotCustomColorBtn_->setToolTip(trKo("사용자 색상 선택..."));
    annotCustomColorBtn_->setFixedSize(22, 22);
    connect(annotCustomColorBtn_, &QToolButton::clicked, this, [this]() {
        const QString kind = annotActiveStyleKind_;
        QColor initial(settings_.annotStyle(kind).color);
        if (auto* tab = currentTab(); tab && tab->hasSelectedAnnotation() && tab->selectedAnnotation().color.isValid()) {
            initial = tab->selectedAnnotation().color;
        }
        const QColor picked = QColorDialog::getColor(initial, this, trKo("주석 색상 선택"));
        if (picked.isValid()) {
            applyAnnotStyleChange(picked, 0.0, 0.0, true, false, false);
        }
    });
    annotRibbonBar_->addWidget(annotCustomColorBtn_);

    annotWidthSep_ = annotRibbonBar_->addSeparator();
    auto* widthWrap = new QWidget(annotRibbonBar_);
    auto* widthLayout = new QHBoxLayout(widthWrap);
    widthLayout->setContentsMargins(4, 0, 4, 0);
    widthLayout->setSpacing(5);
    auto* widthLbl = new QLabel(trKo("두께"), widthWrap);
    widthLbl->setObjectName(QStringLiteral("annotSliderLabel"));
    annotWidthSlider_ = new QSlider(Qt::Horizontal, widthWrap);
    annotWidthSlider_->setObjectName(QStringLiteral("annotWidthSlider"));
    annotWidthSlider_->setRange(1, 24);
    annotWidthSlider_->setSingleStep(1);
    annotWidthSlider_->setPageStep(2);
    annotWidthSlider_->setValue(4);
    annotWidthSlider_->setFixedWidth(84);
    annotWidthSlider_->setToolTip(trKo("선 두께 조절 (0.5~12pt)"));
    annotWidthSlider_->setCursor(Qt::PointingHandCursor);
    annotWidthValueLabel_ = new QLabel(QStringLiteral("2pt"), widthWrap);
    annotWidthValueLabel_->setObjectName(QStringLiteral("annotSliderValue"));
    annotWidthValueLabel_->setFixedWidth(34);
    annotWidthValueLabel_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    widthLayout->addWidget(widthLbl);
    widthLayout->addWidget(annotWidthSlider_);
    widthLayout->addWidget(annotWidthValueLabel_);
    connect(annotWidthSlider_, &QSlider::valueChanged, this, [this](int val) {
        if (annotWidthValueLabel_) {
            const double pt = val * 0.5;
            annotWidthValueLabel_->setText(
                (val % 2 == 0) ? QStringLiteral("%1pt").arg(val / 2)
                               : QStringLiteral("%1pt").arg(pt, 0, 'f', 1));
        }
        if (annotWidthSlider_->isSliderDown()) {
            if (auto* tab = currentTab(); tab && !tab->hasSelectedAnnotation()) {
                const QColor curColor(settings_.annotStyle(annotActiveStyleKind_).color);
                const float op = annotOpacitySlider_ ? static_cast<float>(annotOpacitySlider_->value() / 100.0) : 1.0f;
                tab->canvas()->setAnnotDrawStyle(curColor, static_cast<float>(val * 0.5), op);
                if (tab->secondaryCanvas()) {
                    tab->secondaryCanvas()->setAnnotDrawStyle(curColor, static_cast<float>(val * 0.5), op);
                }
            }
            return;
        }
        if (val != annotWidthCommitted_) {
            annotWidthCommitted_ = val;
            applyAnnotStyleChange(QColor(), val * 0.5, 0.0, false, true, false);
        }
    });
    connect(annotWidthSlider_, &QSlider::sliderReleased, this, [this]() {
        const int val = annotWidthSlider_->value();
        if (val != annotWidthCommitted_) {
            annotWidthCommitted_ = val;
            applyAnnotStyleChange(QColor(), val * 0.5, 0.0, false, true, false);
        }
    });
    annotWidthAction_ = annotRibbonBar_->addWidget(widthWrap);

    annotRibbonBar_->addSeparator();
    auto* opacityWrap = new QWidget(annotRibbonBar_);
    auto* opacityLayout = new QHBoxLayout(opacityWrap);
    opacityLayout->setContentsMargins(4, 0, 4, 0);
    opacityLayout->setSpacing(5);
    auto* opacityLbl = new QLabel(trKo("투명도"), opacityWrap);
    opacityLbl->setObjectName(QStringLiteral("annotSliderLabel"));
    annotOpacitySlider_ = new QSlider(Qt::Horizontal, opacityWrap);
    annotOpacitySlider_->setObjectName(QStringLiteral("annotOpacitySlider"));
    annotOpacitySlider_->setRange(10, 100);
    annotOpacitySlider_->setSingleStep(5);
    annotOpacitySlider_->setPageStep(10);
    annotOpacitySlider_->setValue(100);
    annotOpacitySlider_->setFixedWidth(84);
    annotOpacitySlider_->setToolTip(trKo("투명도 조절 (10~100%)"));
    annotOpacitySlider_->setCursor(Qt::PointingHandCursor);
    annotOpacityValueLabel_ = new QLabel(QStringLiteral("100%"), opacityWrap);
    annotOpacityValueLabel_->setObjectName(QStringLiteral("annotSliderValue"));
    annotOpacityValueLabel_->setFixedWidth(34);
    annotOpacityValueLabel_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    opacityLayout->addWidget(opacityLbl);
    opacityLayout->addWidget(annotOpacitySlider_);
    opacityLayout->addWidget(annotOpacityValueLabel_);
    connect(annotOpacitySlider_, &QSlider::valueChanged, this, [this](int val) {
        if (annotOpacityValueLabel_) {
            annotOpacityValueLabel_->setText(QStringLiteral("%1%").arg(val));
        }
        if (annotOpacitySlider_->isSliderDown()) {
            if (auto* tab = currentTab(); tab && !tab->hasSelectedAnnotation()) {
                const QColor curColor(settings_.annotStyle(annotActiveStyleKind_).color);
                const float wPt = annotWidthSlider_ ? static_cast<float>(annotWidthSlider_->value() * 0.5) : 2.0f;
                tab->canvas()->setAnnotDrawStyle(curColor, wPt, static_cast<float>(val / 100.0));
                if (tab->secondaryCanvas()) {
                    tab->secondaryCanvas()->setAnnotDrawStyle(curColor, wPt, static_cast<float>(val / 100.0));
                }
            }
            return;
        }
        if (val != annotOpacityCommitted_) {
            annotOpacityCommitted_ = val;
            applyAnnotStyleChange(QColor(), 0.0, val / 100.0, false, false, true);
        }
    });
    connect(annotOpacitySlider_, &QSlider::sliderReleased, this, [this]() {
        const int val = annotOpacitySlider_->value();
        if (val != annotOpacityCommitted_) {
            annotOpacityCommitted_ = val;
            applyAnnotStyleChange(QColor(), 0.0, val / 100.0, false, false, true);
        }
    });
    annotRibbonBar_->addWidget(opacityWrap);

    auto* spacer = new QWidget(annotRibbonBar_);
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    annotRibbonBar_->addWidget(spacer);

    annotSelNoteBtn_ = new QToolButton(annotRibbonBar_);
    annotSelNoteBtn_->setText(trKo("메모"));
    annotSelNoteBtn_->setToolTip(trKo("선택한 주석 메모 편집"));
    annotSelNoteBtn_->setToolButtonStyle(Qt::ToolButtonTextOnly);
    annotSelNoteBtn_->setVisible(false);
    connect(annotSelNoteBtn_, &QToolButton::clicked, this, [this]() {
        if (auto* tab = currentTab()) tab->editSelectedAnnotationNote();
    });
    annotRibbonBar_->addWidget(annotSelNoteBtn_);

    annotSelDeleteBtn_ = new QToolButton(annotRibbonBar_);
    annotSelDeleteBtn_->setText(trKo("삭제"));
    annotSelDeleteBtn_->setToolTip(trKo("선택한 주석 삭제 (Delete)"));
    annotSelDeleteBtn_->setToolButtonStyle(Qt::ToolButtonTextOnly);
    annotSelDeleteBtn_->setVisible(false);
    connect(annotSelDeleteBtn_, &QToolButton::clicked, this, [this]() {
        if (auto* tab = currentTab()) tab->deleteSelectedAnnotation();
    });
    annotRibbonBar_->addWidget(annotSelDeleteBtn_);

    auto* mgrBtn = new QToolButton(annotRibbonBar_);
    mgrBtn->setDefaultAction(annotManagerAct_);
    mgrBtn->setToolTip(trKo("주석 관리 (Ctrl+Shift+M)"));
    mgrBtn->setIconSize(QSize(16, 16));
    mgrBtn->setToolButtonStyle(Qt::ToolButtonIconOnly);
    mgrBtn->setAutoRaise(true);
    annotRibbonBar_->addWidget(mgrBtn);

    annotCollapseBtn_ = new QToolButton(annotRibbonBar_);
    annotCollapseBtn_->setText(QStringLiteral("▴"));
    annotCollapseBtn_->setToolTip(trKo("주석 도구 모음 접기"));
    annotCollapseBtn_->setFixedSize(24, 24);
    connect(annotCollapseBtn_, &QToolButton::clicked, this, [this]() {
        annotRibbonUserExpanded_ = false;
        annotRibbonAutoExpanded_ = false;
        if (auto* tab = currentTab()) {
            const auto m = tab->activeAnnotDrawMode();
            if (m == Dx12Canvas::EditOverlayMode::DrawAnnotRect ||
                m == Dx12Canvas::EditOverlayMode::DrawAnnotArrow ||
                m == Dx12Canvas::EditOverlayMode::DrawAnnotInk) {
                tab->canvas()->setEditOverlayMode(Dx12Canvas::EditOverlayMode::None);
            }
            tab->canvas()->clearSelectedAnnotation();
        }
        syncAnnotRibbonBar();
    });
    annotRibbonBar_->addWidget(annotCollapseBtn_);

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
    connect(tabs_, &DocumentTabs::tabCloseRequested, this, [this](int idx) { onCloseTab(idx, true); });
    connect(tabs_, &DocumentTabs::currentChanged, this, &MainWindow::onCurrentTabChanged);
    connect(tabs_, &DocumentTabs::tabActivated, this, [this](int) { showTabs(); });

    stack_->addWidget(homePage_);
    stack_->addWidget(tabs_);
    stack_->setCurrentWidget(homePage_);

    auto* centralHost = new QWidget(this);
    auto* centralLayout = new QVBoxLayout(centralHost);
    centralLayout->setContentsMargins(0, 0, 0, 0);
    centralLayout->setSpacing(0);

    sessionRestoreBanner_ = new QFrame(centralHost);
    sessionRestoreBanner_->setObjectName(QStringLiteral("sessionRestoreBanner"));
    sessionRestoreBanner_->setVisible(false);
    auto* restoreLayout = new QHBoxLayout(sessionRestoreBanner_);
    restoreLayout->setContentsMargins(14, 7, 10, 7);
    restoreLayout->setSpacing(8);
    auto* restoreIcon = new QLabel(sessionRestoreBanner_);
    restoreIcon->setPixmap(fluentIcon(QStringLiteral("undo"), QColor(), 16).pixmap(16, 16));
    sessionRestoreLabel_ = new QLabel(sessionRestoreBanner_);
    sessionRestoreLabel_->setWordWrap(false);
    sessionRestoreAcceptBtn_ = new QPushButton(trKo("탭 복원"), sessionRestoreBanner_);
    sessionRestoreAcceptBtn_->setProperty("accent", true);
    sessionRestoreAcceptBtn_->setAutoDefault(false);
    sessionRestoreAcceptBtn_->setCursor(Qt::PointingHandCursor);
    sessionRestoreDismissBtn_ = new QToolButton(sessionRestoreBanner_);
    sessionRestoreDismissBtn_->setObjectName(QStringLiteral("sessionRestoreCloseBtn"));
    sessionRestoreDismissBtn_->setIcon(fluentIcon(QStringLiteral("close"), QColor(), 14));
    sessionRestoreDismissBtn_->setIconSize(QSize(14, 14));
    sessionRestoreDismissBtn_->setFixedSize(26, 26);
    sessionRestoreDismissBtn_->setToolTip(trKo("닫기"));
    sessionRestoreDismissBtn_->setCursor(Qt::PointingHandCursor);
    restoreLayout->addWidget(restoreIcon);
    restoreLayout->addWidget(sessionRestoreLabel_, 1);
    restoreLayout->addWidget(sessionRestoreAcceptBtn_);
    restoreLayout->addWidget(sessionRestoreDismissBtn_);
    connect(sessionRestoreAcceptBtn_, &QPushButton::clicked, this, [this]() {
        SessionState toRestore = pendingRestoreSession_;
        pendingRestoreSession_ = SessionState{};
        if (sessionRestoreBanner_) sessionRestoreBanner_->setVisible(false);
        applyRestoredSession(toRestore, tabs_->count() == 0);
        scheduleSessionSave();
    });
    connect(sessionRestoreDismissBtn_, &QToolButton::clicked, this, [this]() {
        dismissSessionRestoreBanner(true);
    });

    centralLayout->addWidget(sessionRestoreBanner_);
    centralLayout->addWidget(stack_, 1);
    setCentralWidget(centralHost);

    escShortcut_ = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    escShortcut_->setContext(Qt::WindowShortcut);
    connect(escShortcut_, &QShortcut::activated, this, [this]() {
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
            if (tab->canvas()->editOverlayMode() != Dx12Canvas::EditOverlayMode::None) {
                tab->canvas()->setEditOverlayMode(Dx12Canvas::EditOverlayMode::None);
                return;
            }
            if (tab->canvas()->isNotePlacementMode()) {
                tab->canvas()->setNotePlacementMode(false);
                statusBar()->showMessage(trKo("메모 추가를 취소했습니다."), 3000);
                return;
            }
            if (tab->isSearchOpen()) {
                tab->closeSearch();
            } else {
                tab->canvas()->clearSelection();
            }
        }
    });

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
    pageJumpEdit_->setToolTip(trKo("페이지 번호를 입력하고 Enter를 누르면 바로 이동합니다 (Ctrl+G)"));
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
    zoomStepOutBtn_->setToolTip(trKo("축소 (-1%)"));

    zoomSpin_ = new QSpinBox(zoomBox_);
    zoomSpin_->setRange(25, 3200);
    zoomSpin_->setSingleStep(1);
    zoomSpin_->setSuffix(QStringLiteral("%"));
    zoomSpin_->setButtonSymbols(QAbstractSpinBox::NoButtons);
    zoomSpin_->setAlignment(Qt::AlignCenter);
    zoomSpin_->setKeyboardTracking(false);
    zoomSpin_->setFixedSize(56, 22);
    zoomSpin_->setValue(100);
    zoomSpin_->setToolTip(trKo("화면의 물리 DPI 기준으로 1% 단위로 확대·축소합니다"));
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
    zoomStepInBtn_->setToolTip(trKo("확대 (+1%)"));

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
    fileMenu->addAction(newWindowAct_);
    fileMenu->addAction(annotSaveAct_);
    fileMenu->addAction(annotSaveAsAct_);
    fileMenu->addAction(exportAct_);
    fileMenu->addAction(printAct_);
    fileMenu->addAction(shareAct_);
    fileMenu->addSeparator();
    recentMenu_ = fileMenu->addMenu(fluentIcon(QStringLiteral("recent")), trKo("최근 파일"));
    recentMenu_->setToolTipsVisible(true);
    recentMenu_->menuAction()->setVisible(!embeddedMode_);
    connect(recentMenu_, &QMenu::aboutToShow, this, &MainWindow::rebuildRecentMenu);
    favMenu_ = fileMenu->addMenu(fluentIcon(QStringLiteral("star")), trKo("즐겨찾기"));
    favMenu_->setToolTipsVisible(true);
    favMenu_->menuAction()->setVisible(!embeddedMode_);
    connect(favMenu_, &QMenu::aboutToShow, this, &MainWindow::rebuildFavMenu);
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
    editMenu->addAction(highlightNoteAct_);
    editMenu->addAction(underlineAct_);
    editMenu->addAction(strikeoutAct_);
    editMenu->addAction(noteAct_);
    editMenu->addAction(annotRectAct_);
    editMenu->addAction(annotArrowAct_);
    editMenu->addAction(annotInkAct_);
    editMenu->addAction(signStampAct_);
    editMenu->addAction(formHighlightAct_);
    editMenu->addAction(annotManagerAct_);
    editMenu->addAction(exportAnnotsAct_);
    editMenu->addAction(addBookmarkAct_);
    editMenu->addSeparator();
    editMenu->addAction(searchAct_);
    editMenu->addAction(findNextAct_);
    editMenu->addAction(findPrevAct_);

    QMenu* viewMenu = menuBar_->addMenu(trKo("보기(&V)"));

    QMenu* zoomMenu = viewMenu->addMenu(fluentIcon(QStringLiteral("zoom_in")), trKo("확대 / 축소"));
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

    QMenu* layoutMenu = viewMenu->addMenu(fluentIcon(QStringLiteral("two_page")), trKo("페이지 배치 · 회전"));
    scrollModeGroup_ = new QActionGroup(layoutMenu);
    scrollModeGroup_->setExclusive(true);
    scrollContinuousAct_ = layoutMenu->addAction(
        fluentIcon(QStringLiteral("scroll_continuous")), trKo("연속 스크롤 (부드럽게 연결)"));
    scrollSingleAct_ = layoutMenu->addAction(
        fluentIcon(QStringLiteral("scroll_single")), trKo("페이지별 보기 (한 페이지씩)"));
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
    sidebarPagesAct_ = sidebarMenu_->addAction(fluentIcon(QStringLiteral("pages")), trKo("페이지 번호 목록"));
    sidebarBookmarkAct_ = sidebarMenu_->addAction(fluentIcon(QStringLiteral("notes")), trKo("책갈피"));
    sidebarSearchAct_ = sidebarMenu_->addAction(fluentIcon(QStringLiteral("search")), trKo("찾기"));
    sidebarAnnotAct_ = sidebarMenu_->addAction(fluentIcon(QStringLiteral("notes")), trKo("주석 목록"));
    for (QAction* act : {sidebarNoneAct_, sidebarThumbAct_, sidebarPagesAct_, sidebarBookmarkAct_, sidebarSearchAct_, sidebarAnnotAct_}) {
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
    connect(sidebarAnnotAct_, &QAction::triggered, this, [this]() { selectSidebarMode(QStringLiteral("annotations")); });
    connect(sidebarMenu_, &QMenu::aboutToShow, this, [this]() {
        const QString mode = currentTab() ? currentTab()->sidebarMode() : settings_.sidebarMode();
        sidebarNoneAct_->setChecked(mode == QStringLiteral("none"));
        sidebarThumbAct_->setChecked(mode == QStringLiteral("thumbnails"));
        sidebarPagesAct_->setChecked(mode == QStringLiteral("pages"));
        sidebarBookmarkAct_->setChecked(mode == QStringLiteral("bookmarks"));
        sidebarSearchAct_->setChecked(mode == QStringLiteral("search"));
        sidebarAnnotAct_->setChecked(mode == QStringLiteral("annotations"));
    });
    sidebarMenu_->addSeparator();
    sidebarMenu_->addAction(sidebarCycleAct_);

    QMenu* toolModeMenu = viewMenu->addMenu(fluentIcon(QStringLiteral("text_select")), trKo("마우스 도구"));
    toolModeMenu->addAction(selectToolAct_);
    toolModeMenu->addAction(handAct_);

    ribbonMenu_ = viewMenu->addMenu(fluentIcon(QStringLiteral("settings")), trKo("리본 메뉴"));
    commandBarToggleAct_ = new QAction(trKo("리본 메뉴 표시"), this);
    commandBarToggleAct_->setCheckable(true);
    commandBarToggleAct_->setChecked(!commandBarUserHidden_);
    connect(commandBarToggleAct_, &QAction::toggled, this, [this](bool visible) {
        commandBarUserHidden_ = !visible;
        syncToolbar();
    });

    viewMenu->addAction(rulersAct_);
    viewMenu->addAction(gridAct_);

    QMenu* splitMenu = viewMenu->addMenu(fluentIcon(QStringLiteral("split_h")), trKo("분할 보기"));
    splitGroup_ = new QActionGroup(splitMenu);
    splitGroup_->setExclusive(true);
    splitNoneAct_ = splitMenu->addAction(fluentIcon(QStringLiteral("close")), trKo("분할 해제"));
    splitHorizAct_ = splitMenu->addAction(fluentIcon(QStringLiteral("split_h")), trKo("좌우 분할"));
    splitHorizAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Backslash));
    splitHorizAct_->setShortcutContext(Qt::WindowShortcut);
    splitVertAct_ = splitMenu->addAction(fluentIcon(QStringLiteral("split_v")), trKo("상하 분할"));
    for (QAction* act : {splitNoneAct_, splitHorizAct_, splitVertAct_}) {
        act->setCheckable(true);
        splitGroup_->addAction(act);
    }
    connect(splitNoneAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) tab->setSplitMode(ReaderTab::SplitMode::None);
    });
    connect(splitHorizAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) tab->setSplitMode(ReaderTab::SplitMode::Horizontal);
    });
    connect(splitVertAct_, &QAction::triggered, this, [this]() {
        if (auto* tab = currentTab()) tab->setSplitMode(ReaderTab::SplitMode::Vertical);
    });
    connect(splitMenu, &QMenu::aboutToShow, this, [this]() {
        const auto m = currentTab() ? currentTab()->splitMode() : ReaderTab::SplitMode::None;
        splitNoneAct_->setChecked(m == ReaderTab::SplitMode::None);
        splitHorizAct_->setChecked(m == ReaderTab::SplitMode::Horizontal);
        splitVertAct_->setChecked(m == ReaderTab::SplitMode::Vertical);
    });

    viewMenu->addSeparator();

    appearanceMenu_ = viewMenu->addMenu(fluentIcon(QStringLiteral("moon")), trKo("다크 모드"));
    themeGroup_ = new QActionGroup(appearanceMenu_);
    themeGroup_->setExclusive(true);
    themeSystemAct_ = appearanceMenu_->addAction(trKo("Windows 설정 따름"));
    themeLightAct_ = appearanceMenu_->addAction(trKo("라이트 모드"));
    themeDarkDocAct_ = appearanceMenu_->addAction(trKo("다크 모드 (문서 포함)"));
    themeDarkUiAct_ = appearanceMenu_->addAction(trKo("다크 모드 (문서 제외)"));
    for (QAction* act : {themeSystemAct_, themeLightAct_, themeDarkDocAct_, themeDarkUiAct_}) {
        act->setCheckable(true);
        themeGroup_->addAction(act);
    }
    connect(themeSystemAct_, &QAction::triggered, this, [this]() { applyAppearanceChoice(QStringLiteral("system")); });
    connect(themeLightAct_, &QAction::triggered, this, [this]() { applyAppearanceChoice(QStringLiteral("light")); });
    connect(themeDarkDocAct_, &QAction::triggered, this, [this]() { applyAppearanceChoice(QStringLiteral("dark")); });
    connect(themeDarkUiAct_, &QAction::triggered, this, [this]() { applyAppearanceChoice(QStringLiteral("dark_ui")); });
    connect(appearanceMenu_, &QMenu::aboutToShow, this, &MainWindow::syncAppearanceActions);

    QMenu* displayMenu = viewMenu->addMenu(fluentIcon(QStringLiteral("settings")), trKo("표시 및 렌더링"));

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
    renderDiagAct_ = rendererMenu->addAction(fluentIcon(QStringLiteral("info")), trKo("렌더링 진단"));
    renderDiagAct_->setCheckable(true);
    renderDiagAct_->setChecked(settings_.renderDiagnostics());
    renderDiagAct_->setToolTip(trKo("현재 페이지의 실제 렌더링 경로와 CPU 폴백 사유를 표시합니다."));
    connect(renderDiagAct_, &QAction::toggled, this, [this](bool on) {
        if (!smokeMode_) {
            settings_.setRenderDiagnostics(on);
        }
        syncToolbar();
    });
    copyDiagAct_ = rendererMenu->addAction(fluentIcon(QStringLiteral("copy")), trKo("렌더링 진단 정보 복사"));
    connect(copyDiagAct_, &QAction::triggered, this, [this]() {
        auto* tab = currentTab();
        const QString report = tab
            ? trKo("파일: %1\n페이지: %2/%3\n렌더러: %4\n어댑터: %5\n폴백 사유: %6")
                  .arg(QFileInfo(tab->displayPath()).fileName())
                  .arg(tab->canvas()->currentPage() + 1)
                  .arg(tab->canvas()->pageCount())
                  .arg(tab->canvas()->activeRenderDeviceLabel())
                  .arg(tab->canvas()->adapterName())
                  .arg(tab->canvas()->currentPageFallbackReason().isEmpty()
                           ? trKo("없음")
                           : tab->canvas()->currentPageFallbackReason())
            : trKo("열린 문서 없음");
        if (auto* cb = QApplication::clipboard()) cb->setText(report);
        statusBar()->showMessage(trKo("렌더링 진단 정보를 복사했습니다."), 3000);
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

    QMenu* cacheMenu = displayMenu->addMenu(fluentIcon(QStringLiteral("cache")), trKo("캐시 설정"));
    QMenu* memCacheMenu = cacheMenu->addMenu(fluentIcon(QStringLiteral("cpu")), trKo("렌더 메모리 캐시"));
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
    QMenu* diskCacheMenu = cacheMenu->addMenu(fluentIcon(QStringLiteral("cache")), trKo("디스크 캐시"));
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

    auto* colors = displayMenu->addMenu(fluentIcon(QStringLiteral("magic_wand")), trKo("표시 색상"));
    auto* groupColors = new QActionGroup(colors);
    for (const QString mode : {QString("cmyk"),QString("rgb"),QString("auto")}) {
        auto* item=colors->addAction(mode=="auto" ? trKo("문서에 따라") : mode.toUpper());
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
    QMenu* badgeMenu = displayMenu->addMenu(fluentIcon(QStringLiteral("info")), trKo("탭 상태 표시"));
    tabBadgeGroup_ = new QActionGroup(badgeMenu);
    tabBadgeGroup_->setExclusive(true);
    badgeColorDeviceAct_ = badgeMenu->addAction(trKo("색 공간 / 렌더러 (RGB/GPU, CMYK/GPU)"));
    badgeColorAct_ = badgeMenu->addAction(trKo("색 공간만 (RGB, CMYK)"));
    badgeDeviceAct_ = badgeMenu->addAction(trKo("렌더러만 (GPU, CPU)"));
    badgeModeDeviceAct_ = badgeMenu->addAction(trKo("모드 / 렌더러 (읽기/GPU)"));
    badgeNoneAct_ = badgeMenu->addAction(trKo("끄기"));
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
    auto resolveUnsavedForTool = [this](ReaderTab* tab) -> bool {
        if (!tab || !tab->hasUnsavedAnnotations()) return true;
        QMessageBox box(this);
        box.setIcon(QMessageBox::Question);
        box.setWindowTitle(trKo("저장하지 않은 주석"));
        box.setText(trKo("편집기를 열기 전에 리더의 주석 변경 사항을 어떻게 처리할까요?"));
        QPushButton* saveBtn = box.addButton(trKo("저장 후 편집기 열기"), QMessageBox::AcceptRole);
        QPushButton* discardBtn = box.addButton(trKo("주석 버리고 열기"), QMessageBox::DestructiveRole);
        box.addButton(trKo("취소"), QMessageBox::RejectRole);
        box.exec();
        if (box.clickedButton() == saveBtn) {
            return tab->saveReaderAnnotations();
        }
        if (box.clickedButton() == discardBtn) {
            tab->discardReaderAnnotations();
            return true;
        }
        return false;
    };
    pageOrganizerAct_ = toolsMenu->addAction(fluentIcon(QStringLiteral("pages")), trKo("페이지 구성기..."));
    pageOrganizerAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_P));
    pageOrganizerAct_->setShortcutContext(Qt::WindowShortcut);
    pageOrganizerAct_->setToolTip(trKo("페이지 순서 변경·회전·병합(삽입)·추출·분할·삭제"));
    connect(pageOrganizerAct_, &QAction::triggered, this, [this, resolveUnsavedForTool]() {
        auto* tab = currentTab();
        if (!tab || !tab->canvas()->hasDocument() || tab->isHwpx()) return;
        if (!tab->editRestrictionReason().isEmpty()) {
            QMessageBox::warning(this, trKo("편집할 수 없는 문서"), tab->editRestrictionReason());
            return;
        }
        if (!resolveUnsavedForTool(tab)) return;
        showPageOrganizerDialog(this, tab->displayPath(), tab->canvas()->pageCount(), darkTheme_, [this, tab]() {
            if (homePage_) homePage_->invalidatePreview(tab->displayPath());
            tab->reloadFromDiskPreservingView();
        }, QFileInfo(tab->displayPath()).fileName());
    });
    fullOcrAct_ = toolsMenu->addAction(fluentIcon(QStringLiteral("ocr")), trKo("문서 OCR..."));
    fullOcrAct_->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_R));
    fullOcrAct_->setShortcutContext(Qt::WindowShortcut);
    connect(fullOcrAct_, &QAction::triggered, this, [this, resolveUnsavedForTool]() {
        auto* tab = currentTab();
        if (!tab || !tab->canvas()->hasDocument() || tab->isHwpx()) return;
        if (!tab->editRestrictionReason().isEmpty()) {
            QMessageBox::warning(this, trKo("편집할 수 없는 문서"), tab->editRestrictionReason());
            return;
        }
        if (!resolveUnsavedForTool(tab)) return;
        if (showFullOcrDialog(this, tab->displayPath(), tab->canvas()->pageCount(), tab->canvas()->currentPage(),
                              nullptr, QFileInfo(tab->displayPath()).fileName())) {
            if (homePage_) homePage_->invalidatePreview(tab->displayPath());
            tab->reloadFromDiskPreservingView();
        }
    });
    toolsMenu->addSeparator();
    compressPdfAct_ = toolsMenu->addAction(fluentIcon(QStringLiteral("compress")), trKo("PDF 압축..."));
    connect(compressPdfAct_, &QAction::triggered, this, [this]() {
        auto* tab = currentTab();
        const QString src = (tab && !tab->isHwpx()) ? tab->displayPath() : QString();
        const QString out = showCompressPdfDialog(this, src);
        if (!out.isEmpty()) openDocument(out);
    });
    imagesToPdfAct_ = toolsMenu->addAction(fluentIcon(QStringLiteral("image")), trKo("이미지 → PDF..."));
    connect(imagesToPdfAct_, &QAction::triggered, this, [this]() {
        const QString out = showImagesToPdfDialog(this);
        if (!out.isEmpty()) openDocument(out);
    });
    toolsMenu->addSeparator();
    visualDiffAct_ = toolsMenu->addAction(fluentIcon(QStringLiteral("compare")), trKo("문서 비교 (시각적 차이)..."));
    connect(visualDiffAct_, &QAction::triggered, this, [this]() {
        auto* tab = currentTab();
        const QString src = (tab && !tab->isHwpx()) ? tab->displayPath() : QString();
        showVisualDiffDialog(this, src, darkTheme_);
    });
    sanitizeAct_ = toolsMenu->addAction(fluentIcon(QStringLiteral("shield")), trKo("제출 전 개인정보 정리..."));
    connect(sanitizeAct_, &QAction::triggered, this, [this, resolveUnsavedForTool]() {
        auto* tab = currentTab();
        if (!tab || !tab->canvas()->hasDocument() || tab->isHwpx()) return;
        if (!tab->editRestrictionReason().isEmpty()) {
            QMessageBox::warning(this, trKo("편집할 수 없는 문서"), tab->editRestrictionReason());
            return;
        }
        if (!resolveUnsavedForTool(tab)) return;
        const QString out = showPdfSanitizeDialog(this, tab->displayPath(), darkTheme_);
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
    recentMenu_->setMaximumWidth(360);
    const QStringList paths = settings_.recentFiles();
    if (paths.isEmpty()) {
        QAction* empty = recentMenu_->addAction(trKo("(최근 파일 없음)"));
        empty->setEnabled(false);
        return;
    }
    constexpr int kMaxRecentMenuItems = 10;
    const QFontMetrics fm(recentMenu_->font());
    const int limit = std::min<int>(kMaxRecentMenuItems, static_cast<int>(paths.size()));
    for (int i = 0; i < limit; ++i) {
        const QString& path = paths[i];
        const QFileInfo fi(path);
        const QString parentName = fi.dir().dirName();
        const QString rawLabel = parentName.isEmpty()
                                     ? fi.fileName()
                                     : QStringLiteral("%1 — %2").arg(fi.fileName(), parentName);
        const QString label = fm.elidedText(rawLabel, Qt::ElideMiddle, 280);
        QAction* act = recentMenu_->addAction(label);
        act->setToolTip(QDir::toNativeSeparators(path));
        connect(act, &QAction::triggered, this, [this, path]() { openDocument(path); });
    }
    if (paths.size() > kMaxRecentMenuItems) {
        QAction* showAllAct = recentMenu_->addAction(
            trKo("홈에서 모두 보기 (%1)...").arg(paths.size()));
        connect(showAllAct, &QAction::triggered, this, &MainWindow::showHome);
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
    favMenu_->setMaximumWidth(360);
    if (auto* tab = currentTab(); tab && !tab->displayPath().isEmpty()) {
        const QString curPath = tab->displayPath();
        const bool isFav = settings_.isFavorite(curPath);
        QAction* toggleCur = favMenu_->addAction(
            fluentIcon(isFav ? QStringLiteral("star_filled") : QStringLiteral("star")),
            isFav ? trKo("현재 파일을 즐겨찾기에서 제거")
                  : trKo("현재 파일을 즐겨찾기에 추가"));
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
        QAction* empty = favMenu_->addAction(trKo("(즐겨찾기 없음)"));
        empty->setEnabled(false);
        return;
    }
    const QFontMetrics fm(favMenu_->font());
    for (const QString& path : paths) {
        const QFileInfo fi(path);
        const QString parentName = fi.dir().dirName();
        const QString rawLabel = parentName.isEmpty()
                                     ? fi.fileName()
                                     : QStringLiteral("%1 — %2").arg(fi.fileName(), parentName);
        const QString label = fm.elidedText(rawLabel, Qt::ElideMiddle, 280);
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
    syncAnnotRibbonBar();
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(i))) {
            tab->applyTheme(dark, docNight);
            if (tab->isEditing()) {
                tab->embeddedEditor()->applyTheme(dark, docNight);
            }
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
        const QString docLabel = settings_.documentNight() ? trKo("문서 포함") : trKo("문서 제외");
        themeRibbonBtn_->setToolTip(
            trKo("다크 모드 (%1). 우클릭하여 문서 포함/제외를 선택합니다.").arg(docLabel));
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
            if (tab->secondaryCanvas()) tab->secondaryCanvas()->setCpuMode(cpuDefault_);
            if (tab->isEditing()) {
                tab->embeddedEditor()->setCpuMode(cpuDefault_);
            }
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
            if (tab->secondaryCanvas()) tab->secondaryCanvas()->setMemoryCacheLimitMb(clamped);
        }
    }
    statusBar()->showMessage(
        clamped == 0 ? trKo("렌더 메모리 캐시를 자동 모드로 설정했습니다.")
                     : trKo("렌더 메모리 캐시를 %1 MB로 적용했습니다.").arg(clamped),
        3000);
}

void MainWindow::applyDisplayCalibrationSetting(const QHash<QString, DisplayCalibration>& map) {
    if (tabs_) {
        for (int i = 0; i < tabs_->count(); ++i) {
            if (auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(i))) {
                tab->canvas()->setDisplayCalibrations(map);
                if (tab->secondaryCanvas()) tab->secondaryCanvas()->setDisplayCalibrations(map);
            }
        }
    }
    for (int i = editorWindows_.size() - 1; i >= 0; --i) {
        if (auto* ed = editorWindows_.at(i).data()) {
            ed->setDisplayCalibrations(map);
        } else {
            editorWindows_.removeAt(i);
        }
    }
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
        if (fullScreenPrevMaximized_) {
            showNormal();
            if (fullScreenPrevNormalGeometry_.isValid()) {
                setGeometry(fullScreenPrevNormalGeometry_);
            }
            enableWindowsAeroSnapFrame(this);
            showMaximized();
        } else {
            showNormal();
            if (fullScreenPrevNormalGeometry_.isValid()) {
                setGeometry(fullScreenPrevNormalGeometry_);
            }
            enableWindowsAeroSnapFrame(this);
        }
        QTimer::singleShot(0, this, [this]() {
            if (!presentationActive_ && !isFullScreen() && !isMinimized()) {
                enableWindowsAeroSnapFrame(this);
            }
        });
    } else {
        fullScreenPrevMaximized_ = isMaximized();
        fullScreenPrevNormalGeometry_ = normalGeometry();
        disableWindowsAeroSnapFrame(this);
        showFullScreen();
    }
    const bool full = isFullScreen();
    if (chrome_) {
        chrome_->setVisible(!full);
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
        presentationPrevNormalGeometry_ = normalGeometry();
        presentationPrevPage_ = tab->canvas()->currentPage();
        presentationPrevZoom_ = tab->canvas()->zoom();
        presentationPrevScrollX_ = tab->canvas()->scrollX();
        presentationPrevScrollY_ = tab->canvas()->scrollY();
        presentationPrevSidebar_ = tab->sidebarMode();

        tab->setPresentationChromeHidden(true);
        if (chrome_) chrome_->setVisible(false);
        if (sessionRestoreBanner_) sessionRestoreBanner_->setVisible(false);
        commandBar_->setVisible(false);
        if (annotRibbonBar_) annotRibbonBar_->setVisible(false);
        statusBar()->setVisible(false);
        disableWindowsAeroSnapFrame(this);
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
            showNormal();
            if (presentationPrevNormalGeometry_.isValid()) {
                setGeometry(presentationPrevNormalGeometry_);
            }
            enableWindowsAeroSnapFrame(this);
            showMaximized();
        } else {
            showNormal();
            if (presentationPrevNormalGeometry_.isValid()) {
                setGeometry(presentationPrevNormalGeometry_);
            }
            enableWindowsAeroSnapFrame(this);
        }
        if (!isFullScreen()) {
            QTimer::singleShot(0, this, [this]() {
                if (!presentationActive_ && !isFullScreen() && !isMinimized()) {
                    enableWindowsAeroSnapFrame(this);
                }
            });
        }
        if (chrome_) chrome_->setVisible(!isFullScreen());
        if (tab) {
            tab->setPresentationChromeHidden(false);
            tab->setSidebarMode(presentationPrevSidebar_);
        }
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

void MainWindow::openEditor(const QString& pdfPath) {
    if (isEditorBlocked()) return;
    QString path = pdfPath;
    if (auto* active = currentTab(); path.isEmpty() && active && !active->displayPath().isEmpty()) {
        path = active->displayPath();
    }
    if (path.endsWith(QStringLiteral(".hwpx"), Qt::CaseInsensitive)) {
        for (int i = 0; i < tabs_->count(); ++i) {
            auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(i));
            if (tab && QFileInfo(tab->displayPath()) == QFileInfo(path)) {
                tabs_->setCurrentWidget(tab);
                showTabs();
                if (tab->openDockedHwpxEditor()) {
                    statusBar()->showMessage(trKo("HWPX 실시간 편집 패널을 열었습니다."), 3500);
                }
                return;
            }
        }
        if (showHwpxEditorDialog(this, path, darkTheme_)) {
            for (int i = 0; i < tabs_->count(); ++i) {
                auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(i));
                if (tab && QFileInfo(tab->displayPath()) == QFileInfo(path)) {
                    tab->reloadFromDiskPreservingView();
                }
            }
            statusBar()->showMessage(trKo("HWPX 문서를 저장하고 다시 불러왔습니다."), 4000);
        }
        return;
    }
    if (path.endsWith(QStringLiteral(".hwp"), Qt::CaseInsensitive)) {
        QMessageBox::information(this, QStringLiteral("Leaflet"),
                                 trKo("구형 바이너리 .hwp 파일은 읽기 전용입니다. .hwpx 파일만 직접 편집할 수 있습니다."));
        return;
    }
    if (!path.endsWith(".pdf", Qt::CaseInsensitive))
        path = QFileDialog::getOpenFileName(this, trKo("PDF 편집"), {}, "PDF (*.pdf)");
    if (path.isEmpty()) return;

    const QString canonical = QFileInfo(path).canonicalFilePath();
    const QString matchKey = canonical.isEmpty() ? QFileInfo(path).absoluteFilePath() : canonical;

    // Locate matching tab or open it first so every editor lives inside its own tab.
    ReaderTab* targetTab = nullptr;
    for (int i = 0; i < tabs_->count(); ++i) {
        auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(i));
        if (!tab) continue;
        const QString tCanon = QFileInfo(tab->displayPath()).canonicalFilePath();
        const QString tKey = tCanon.isEmpty() ? QFileInfo(tab->displayPath()).absoluteFilePath() : tCanon;
        if (QString::compare(tKey, matchKey, Qt::CaseInsensitive) == 0) {
            targetTab = tab;
            break;
        }
    }
    if (!targetTab) {
        if (!openDocument(path)) return;
        targetTab = currentTab();
        if (!targetTab) return;
    }

    tabs_->setCurrentWidget(targetTab);
    showTabs();
    if (targetTab->isEditing()) {
        syncToolbar();
        return;
    }

    if (!targetTab->editRestrictionReason().isEmpty()) {
        QMessageBox::warning(this, trKo("편집할 수 없는 문서"),
                             targetTab->editRestrictionReason());
        return;
    }

    // Prompt before unlocking a PDF/A-protected document for editing.
    if (targetTab->isPdfAProtected()) {
        QMessageBox box(this);
        box.setIcon(QMessageBox::Question);
        box.setWindowTitle(trKo("PDF/A 보호 문서"));
        box.setText(trKo("이 문서는 %1 표준을 준수합니다.\n편집을 사용하면 저장 시 PDF/A 규격이 해제될 수 있습니다. 편집을 진행할까요?")
                        .arg(targetTab->pdfaLabel()));
        QPushButton* unlockBtn = box.addButton(trKo("편집 사용"), QMessageBox::AcceptRole);
        QPushButton* cancelBtn = box.addButton(trKo("취소"), QMessageBox::RejectRole);
        box.setDefaultButton(cancelBtn);
        box.setEscapeButton(cancelBtn);
        box.exec();
        if (box.clickedButton() != unlockBtn) return;
        targetTab->unlockPdfAEditing();
    }

    // Prompt before handing off a PDF that has unsaved reader annotations.
    if (targetTab->hasUnsavedAnnotations()) {
        QMessageBox box(this);
        box.setIcon(QMessageBox::Question);
        box.setWindowTitle(trKo("저장하지 않은 주석"));
        box.setText(trKo("편집기를 열기 전에 리더의 주석 변경 사항을 어떻게 처리할까요?"));
        QPushButton* saveBtn = box.addButton(trKo("저장 후 편집기 열기"), QMessageBox::AcceptRole);
        QPushButton* discardBtn = box.addButton(trKo("주석 버리고 열기"), QMessageBox::DestructiveRole);
        box.addButton(trKo("취소"), QMessageBox::RejectRole);
        box.exec();
        if (box.clickedButton() == saveBtn) {
            if (!targetTab->saveReaderAnnotations()) return;
        } else if (box.clickedButton() == discardBtn) {
            targetTab->discardReaderAnnotations();
        } else {
            return;
        }
    }

    EditorLaunchOptions opts;
    opts.pdfPath = path;
    opts.sceneService = sceneService_;
    opts.sidebarWidth = settings_.thumbnailWidth();
    opts.cpuDefault = cpuDefault_;
    opts.darkTheme = darkTheme_;
    opts.docNight = settings_.documentNight();
    opts.embeddedInHost = true;
    opts.initialView = targetTab->captureViewState();
    QPointer<MainWindow> self(this);
    QPointer<ReaderTab> safeTab(targetTab);
    opts.onSavedInPlace = [self, safeTab]() {
        if (!self || !safeTab) return;
        safeTab->reloadFromDiskPreservingView();
    };
    opts.onCloseRequested = [self, safeTab]() {
        if (self && safeTab) self->closeTabEditor(safeTab.data());
    };
    opts.onTitleChanged = [self, safeTab](const QString& title) {
        if (!self || !safeTab) return;
        const int idx = self->tabs_->indexOf(safeTab.data());
        if (idx >= 0) {
            self->tabs_->setTabText(idx, safeTab->tabTitle(self->settings_.tabBadgeMode()));
        }
        if (self->currentTab() == safeTab.data()) {
            self->setWindowTitle(title);
        }
    };

    auto* editor = new EditorWindow(std::move(opts), targetTab);
    targetTab->attachEditor(editor);
    syncToolbar();
}

void MainWindow::closeTabEditor(ReaderTab* tab) {
    if (!tab || !tab->isEditing()) return;
    tab->detachEditor();
    syncToolbar();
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
    if (!pendingRestoreSession_.tabs.isEmpty() && tabs_ && tabs_->count() == 0) {
        return;
    }
    SessionState state = captureSessionState();
    state.cleanShutdown = false;
    settings_.saveSession(state);
    for (const SessionTabState& ts : state.tabs) {
        if (!ts.path.isEmpty() && ts.view.valid) {
            settings_.saveReadingPosition(ts.path, ts.view);
        }
    }
}

void MainWindow::applyRestoredSession(const SessionState& state, bool switchToRestored) {
    const int prevIndex = tabs_ ? tabs_->currentIndex() : -1;
    const bool prevOnTabs = (stack_->currentWidget() == tabs_);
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
    if (switchToRestored) {
        if (restoredActive >= 0 && restoredActive < tabs_->count()) {
            tabs_->setCurrentIndex(restoredActive);
            showTabs();
        }
    } else if (prevOnTabs && prevIndex >= 0 && prevIndex < tabs_->count()) {
        tabs_->setCurrentIndex(prevIndex);
        showTabs();
    }
}

void MainWindow::showSessionRestoreBanner(const SessionState& state, bool fromCrash) {
    if (!sessionRestoreBanner_ || !sessionRestoreLabel_ || state.tabs.isEmpty()) return;
    pendingRestoreSession_ = state;
    const int count = state.tabs.size();
    const QString firstName = QFileInfo(state.tabs.first().path).fileName();
    QString msg;
    if (fromCrash) {
        msg = (count == 1)
                  ? trKo("이전 세션이 정상 종료되지 않았습니다. 탭 1개(%1)를 복원할까요?").arg(firstName)
                  : trKo("이전 세션이 정상 종료되지 않았습니다. 탭 %1개(%2 외 %3개)를 복원할까요?")
                        .arg(count)
                        .arg(firstName)
                        .arg(count - 1);
    } else {
        msg = (count == 1)
                  ? trKo("이전 세션의 탭 1개(%1)를 다시 열까요?").arg(firstName)
                  : trKo("이전 세션의 탭 %1개(%2 외 %3개)를 다시 열까요?")
                        .arg(count)
                        .arg(firstName)
                        .arg(count - 1);
    }
    sessionRestoreLabel_->setText(msg);

    QStringList names;
    const int previewCount = std::min(count, 8);
    for (int i = 0; i < previewCount; ++i) {
        names.append(QFileInfo(state.tabs[i].path).fileName());
    }
    if (count > previewCount) {
        names.append(trKo("외 %1개").arg(count - previewCount));
    }
    const QString tip = names.join(QLatin1Char('\n'));
    sessionRestoreLabel_->setToolTip(tip);
    if (sessionRestoreAcceptBtn_) sessionRestoreAcceptBtn_->setToolTip(tip);

    sessionRestoreBanner_->setProperty("crash", fromCrash);
    if (auto* st = sessionRestoreBanner_->style()) {
        st->unpolish(sessionRestoreBanner_);
        st->polish(sessionRestoreBanner_);
    }
    sessionRestoreBanner_->setVisible(!presentationActive_);
}

void MainWindow::dismissSessionRestoreBanner(bool persistCurrent) {
    pendingRestoreSession_ = SessionState{};
    if (sessionRestoreBanner_) {
        sessionRestoreBanner_->setVisible(false);
    }
    if (persistCurrent) {
        scheduleSessionSave();
    }
}

void MainWindow::startSingleInstanceServer(const QString& serverName) {
    if (singleInstanceServer_ || serverName.isEmpty()) return;
    QLocalSocket probe;
    probe.connectToServer(serverName);
    if (probe.waitForConnected(150)) {
        probe.disconnectFromServer();
        return;
    }
    QLocalServer::removeServer(serverName);
    singleInstanceServer_ = new QLocalServer(this);
    if (!singleInstanceServer_->listen(serverName)) {
        delete singleInstanceServer_;
        singleInstanceServer_ = nullptr;
        return;
    }
    connect(singleInstanceServer_, &QLocalServer::newConnection, this, [this]() {
        while (QLocalSocket* client = singleInstanceServer_->nextPendingConnection()) {
            auto recvBuf = std::make_shared<QByteArray>();
            connect(client, &QLocalSocket::readyRead, this, [this, client, recvBuf]() {
                recvBuf->append(client->readAll());
                int nl = -1;
                while ((nl = recvBuf->indexOf('\n')) >= 0) {
                    const QByteArray line = recvBuf->left(nl).trimmed();
                    recvBuf->remove(0, nl + 1);
                    if (line.isEmpty()) continue;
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

void MainWindow::restoreStartupSession(const QStringList& initialPdfs, bool restoreSessionTabs) {
    if (smokeMode_ || embeddedMode_) {
        for (const QString& p : initialPdfs) {
            if (!p.isEmpty()) openDocument(p);
        }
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

    SessionState filtered = state;
    filtered.tabs.clear();
    filtered.activeIndex = -1;
    for (int i = 0; i < state.tabs.size(); ++i) {
        const SessionTabState& ts = state.tabs[i];
        if (ts.path.isEmpty() || !QFileInfo::exists(ts.path) || !isSupportedDocument(ts.path)) {
            continue;
        }
        if (i == state.activeIndex) {
            filtered.activeIndex = filtered.tabs.size();
        }
        filtered.tabs.append(ts);
    }
    if (filtered.activeIndex < 0 && !filtered.tabs.isEmpty()) {
        filtered.activeIndex = 0;
    }

    if ((restoreSessionTabs || fromUpdate) && !filtered.tabs.isEmpty()) {
        if (fromUpdate) {
            applyRestoredSession(filtered, initialPdfs.isEmpty());
        } else if (!state.cleanShutdown) {
            showSessionRestoreBanner(filtered, true);
        } else {
            const QString mode = settings_.sessionRestoreMode();
            if (mode == QLatin1String("auto")) {
                applyRestoredSession(filtered, initialPdfs.isEmpty());
            } else if (mode == QLatin1String("ask")) {
                showSessionRestoreBanner(filtered, false);
            }
        }
    }

    initializingSession_ = true;
    for (const QString& p : initialPdfs) {
        if (!p.isEmpty() && QFileInfo::exists(p)) {
            openDocument(p);
        }
    }
    initializingSession_ = false;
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
                    trKo("최신 버전 정보를 확인할 수 없습니다.\n%1").arg(netErrStr));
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
                    trKo("현재 최신 버전(v%1)을 사용 중입니다.").arg(QStringLiteral(LEAFLET_APP_VERSION)));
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
            trKo("Leaflet %1 업데이트가 있습니다.\n자세히 볼까요?").arg(update.version));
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
        trKo("업데이트를 설치하고 Leaflet을 종료할까요?\n열려 있는 탭은 다음 실행 시 복원됩니다."));
    if (answer != QMessageBox::Yes) return;
    if (!confirmUnsavedBeforeClosing()) return;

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
        onCloseTab(index, false);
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
        renderDiagLabel_->setText(trKo("%1 변환 중...").arg(docLabel));
        renderDiagLabel_->setToolTip(trKo("%1 문서를 변환하는 중입니다.").arg(docLabel));
        return;
    }
    if (!hasDoc) {
        renderDiagLabel_->setText(trKo("대기"));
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
        shortReason = trKo("소프트/클립 마스크");
    } else if (rawReason.contains(QStringLiteral("group"), Qt::CaseInsensitive) ||
               rawReason.contains(QStringLiteral("blend"), Qt::CaseInsensitive) ||
               rawReason.contains(QStringLiteral("transparency"), Qt::CaseInsensitive)) {
        shortReason = trKo("투명도/블렌드");
    } else if (rawReason.contains(QStringLiteral("limit"), Qt::CaseInsensitive) ||
               rawReason.contains(QStringLiteral("memory"), Qt::CaseInsensitive)) {
        shortReason = trKo("장면 메모리 제한");
    } else if (!rawReason.isEmpty()) {
        shortReason = (rawReason.size() > 24) ? (rawReason.left(24) + QStringLiteral("…")) : rawReason;
    }

    QString summary;
    if (cpuMode) {
        summary = trKo("CPU 렌더링");
    } else if (fallback) {
        summary = trKo("CPU 렌더링 · 폴백");
        if (!shortReason.isEmpty()) {
            summary += QStringLiteral(" · ") + shortReason;
        }
    } else if (gpuReady) {
        summary = trKo("GPU 렌더링 · %1").arg(c->backendLabel());
    } else {
        summary = trKo("GPU 준비 중");
    }
    if (c->isDocumentNight()) {
        summary += trKo(" · 야간");
    }
    const QString powerSource = onBattery_ ? trKo("배터리") : trKo("전원");
    const QString powerProfile = powerSaver_ ? trKo("절전") : trKo("성능");
    summary += QStringLiteral(" · %1 · %2").arg(powerSource, powerProfile);
    renderDiagLabel_->setText(summary);

    const bool cpuPath = cpuMode || fallback;
    QStringList lines;
    lines << (cpuPath
                  ? trKo("CPU 담당: PDF 해석, 페이지 미리보기 및 타일 래스터화")
                  : trKo("CPU 담당: PDF 해석, GPU 장면 준비(경로·글리프·그리기 명령)"));
    if (cpuMode) {
        lines << trKo("GPU 담당: 사용 안 함");
    } else if (cpuPath) {
        lines << trKo("GPU 담당: 타일 표시 및 합성");
    } else {
        lines << trKo("GPU 담당: 벡터·텍스트·이미지 그리기, 클리핑 및 합성");
    }
    if (!c->adapterName().isEmpty()) {
        lines << trKo("GPU 어댑터: %1").arg(c->adapterName());
    }
    if (fallback && !rawReason.isEmpty()) {
        lines << trKo("폴백 사유: %1").arg(rawReason);
    }
    if (powerSaver_) {
        QStringList causes;
        if (powerEnergySaver_) {
            causes << trKo("Windows 에너지 절약 모드");
        }
        if (powerEfficiencyOverlay_) {
            causes << trKo("Windows 전원 모드: 최고의 전원 효율성");
        }
        const QString causeText = causes.isEmpty()
                                      ? trKo("절전")
                                      : causes.join(QStringLiteral(", "));
        lines << trKo("전원 상태: %1 · 절전 (%2 — 저전력 GPU·EcoQoS·프리페치 절제)")
                     .arg(powerSource, causeText);
    } else if (onBattery_) {
        lines << trKo("전원 상태: 배터리 · 성능 (배터리 구동, 저전력 GPU 우선)");
    } else {
        lines << trKo("전원 상태: 전원 · 성능");
    }
    renderDiagLabel_->setToolTip(lines.join(QLatin1Char('\n')));
}

void MainWindow::applyRibbonVisibility() {
    QVector<bool> visible(ribbonSlots_.size(), false);
    for (int i = 0; i < ribbonSlots_.size(); ++i) {
        if (!ribbonSlots_[i].isSeparator) {
            visible[i] = !hiddenRibbonItems_.contains(ribbonSlots_[i].id);
        }
    }
    bool sawItemSinceSep = false;
    for (int i = 0; i < ribbonSlots_.size(); ++i) {
        const RibbonSlot& slot = ribbonSlots_[i];
        if (!slot.isSeparator) {
            if (slot.toolbarAction) slot.toolbarAction->setVisible(visible[i]);
            if (visible[i]) sawItemSinceSep = true;
            continue;
        }
        bool hasVisibleAfter = false;
        for (int j = i + 1; j < ribbonSlots_.size(); ++j) {
            if (ribbonSlots_[j].isSeparator) continue;
            if (visible[j]) {
                hasVisibleAfter = true;
                break;
            }
        }
        const bool showSep = sawItemSinceSep && hasVisibleAfter;
        if (slot.toolbarAction) slot.toolbarAction->setVisible(showSep);
        if (showSep) sawItemSinceSep = false;
    }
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
    auto normDocPath = [](const QString& p) {
        const QFileInfo fi(p);
        const QString canon = fi.canonicalFilePath();
        return canon.isEmpty() ? QDir::cleanPath(fi.absoluteFilePath()) : canon;
    };
    const QString targetCanon = normDocPath(path);
    for (int i = 0; i < tabs_->count(); ++i) {
        auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(i));
        if (tab && !targetCanon.isEmpty() &&
            normDocPath(tab->displayPath()).compare(targetCanon, Qt::CaseInsensitive) == 0) {
            tabs_->setCurrentIndex(i);
            if (overrideView && overrideView->valid) {
                tab->applyViewState(*overrideView);
            }
            if (!initializingSession_ && !pendingRestoreSession_.tabs.isEmpty()) {
                dismissSessionRestoreBanner(true);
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
    tab->canvas()->setDisplayCalibrations(settings_.displayCalibrations());
    tab->setRulersVisible(settings_.showRulers());
    tab->setGridVisible(settings_.showGrid());
    tab->canvas()->setContinuousScroll(settings_.pageScrollMode() != QStringLiteral("single"));
    tab->setAnnotationSidecarMode(settings_.annotationSidecarAutosave());
    tab->setSidebarMode(settings_.sidebarMode());
    connect(tab, &ReaderTab::requestOcr, this, [this]() {
        if (fullOcrAct_ && fullOcrAct_->isEnabled()) {
            fullOcrAct_->trigger();
        }
    });
    connect(tab, &ReaderTab::exitPresentationRequested, this, [this]() {
        if (presentationActive_) {
            togglePresentationMode();
        }
    });
    connect(tab, &ReaderTab::annotSelectionChanged, this, [this](bool selected, const PdfAnnot& annot) {
        Q_UNUSED(annot);
        if (selected) {
            annotRibbonAutoExpanded_ = true;
            if (!annot.type.isEmpty()) annotActiveStyleKind_ = annot.type;
        }
        syncAnnotRibbonBar();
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
        if (!smokeMode_ && !err.isEmpty() && err != trKo("암호 입력이 취소되었습니다.")) {
            QMessageBox::warning(this, trKo("문서 열기 실패"), err);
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
        QMessageBox::warning(this, trKo("문서 변환 실패"), msg);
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
    if (!initializingSession_ && !pendingRestoreSession_.tabs.isEmpty()) {
        dismissSessionRestoreBanner(false);
    }
    showTabs();
    scheduleSessionSave();
    return true;
}

void MainWindow::onOpenDialog() {
    const QStringList paths = QFileDialog::getOpenFileNames(
        this,
        trKo("문서 열기"),
        QString(),
        trKo("지원 문서 (*.pdf *.epub *.ai *.eps *.hwp *.hwpx);;PDF 파일 (*.pdf);;전자책 (*.epub);;Illustrator / EPS (*.ai *.eps);;한글 문서 (*.hwp *.hwpx);;모든 파일 (*.*)")
    );
    for (const QString& path : paths) {
        if (!path.isEmpty()) {
            openDocument(path);
        }
    }
}

void MainWindow::onCloseTab(int index, bool recordClosed) {
    if (auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(index))) {
        if (tab->isEditing()) {
            tabs_->setCurrentIndex(index);
            showTabs();
            if (!tab->embeddedEditor()->requestClose()) return;
            tab->detachEditor();
        }
        if (!smokeMode_ && !embeddedMode_ && tab->hasUnsavedAnnotations()) {
            tabs_->setCurrentIndex(index);
            QMessageBox box(this);
            box.setIcon(QMessageBox::Question);
            box.setWindowTitle(trKo("저장하지 않은 주석"));
            box.setText(trKo("'%1'에 저장하지 않은 주석 변경 사항이 있습니다.\n저장할까요?")
                            .arg(QFileInfo(tab->displayPath()).fileName()));
            QPushButton* saveBtn = box.addButton(trKo("저장"), QMessageBox::AcceptRole);
            QPushButton* discardBtn = box.addButton(trKo("저장 안 함"), QMessageBox::DestructiveRole);
            QPushButton* cancelBtn = box.addButton(trKo("취소"), QMessageBox::RejectRole);
            box.setDefaultButton(saveBtn);
            box.setEscapeButton(cancelBtn);
            box.exec();
            if (box.clickedButton() == saveBtn) {
                if (!tab->saveReaderAnnotations()) return;
            } else if (box.clickedButton() != discardBtn) {
                return;
            }
        }
        const QString p = tab->displayPath();
        if (recordClosed && !p.isEmpty()) {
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
    if (presentationActive_) {
        togglePresentationMode();
    }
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
    QAction* detachAct = menu.addAction(fluentIcon(QStringLiteral("external")), trKo("새 창으로 탭 이동"));
    detachAct->setEnabled(!tab->displayPath().isEmpty());
    QAction* revealAct = menu.addAction(
        fluentIcon(QStringLiteral("external")), trKo("탐색기에서 현재 위치 열기"));
    revealAct->setEnabled(!tab->displayPath().isEmpty());
    menu.addSeparator();
    QAction* reopenAct = menu.addAction(trKo("닫은 탭 다시 열기"));
    reopenAct->setEnabled(!closedTabs_.isEmpty());
    QAction* closeAct = menu.addAction(fluentIcon(QStringLiteral("close")), trKo("탭 닫기"));
    QAction* closeRightAct = menu.addAction(trKo("오른쪽 탭 닫기"));
    closeRightAct->setEnabled(idx + 1 < tabs_->count());
    QAction* closeOthersAct = menu.addAction(trKo("다른 탭 모두 닫기"));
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

void MainWindow::shareCurrentDocument() {
    ReaderTab* tab = currentTab();
    if (!tab || tab->displayPath().isEmpty() || !QFileInfo::exists(tab->displayPath())) {
        return;
    }
    if (tab->hasUnsavedAnnotations()) {
        QMessageBox box(this);
        box.setIcon(QMessageBox::Question);
        box.setWindowTitle(trKo("문서 공유"));
        box.setText(trKo("저장하지 않은 주석 변경 사항이 있습니다.\n저장한 뒤 공유할까요?"));
        QPushButton* saveBtn = box.addButton(trKo("저장 후 공유"), QMessageBox::AcceptRole);
        QPushButton* asIsBtn = box.addButton(trKo("현재 파일 그대로 공유"), QMessageBox::DestructiveRole);
        QPushButton* cancelBtn = box.addButton(trKo("취소"), QMessageBox::RejectRole);
        box.setDefaultButton(saveBtn);
        box.setEscapeButton(cancelBtn);
        box.exec();
        if (box.clickedButton() == saveBtn) {
            if (!tab->saveReaderAnnotations()) return;
        } else if (box.clickedButton() != asIsBtn) {
            return;
        }
    }
    QString shareErr;
    if (!showWindowsShareUiForFile(this, tab->displayPath(), &shareErr)) {
        auto* mime = new QMimeData();
        mime->setUrls({QUrl::fromLocalFile(QFileInfo(tab->displayPath()).absoluteFilePath())});
        if (auto* cb = QApplication::clipboard()) {
            cb->setMimeData(mime);
        } else {
            delete mime;
        }
        statusBar()->showMessage(trKo("Windows 공유 창을 열 수 없어 파일을 클립보드에 복사했습니다."), 4000);
    }
}

void MainWindow::setReaderActionsForEditorMode(bool inEditor) {
    if (escShortcut_) {
        escShortcut_->setEnabled(!inEditor);
    }
    if (!inEditor) {
        return;
    }
    for (QAction* act : {
             openLocationAct_,
             closeTabAct_,
             printAct_,
             shareAct_,
             openEditorAct_,
             pageOrganizerAct_,
             fullOcrAct_,
             copyAct_,
             copyReadingOrderAct_,
             selectAllAct_,
             highlightAct_,
             highlightNoteAct_,
             underlineAct_,
             strikeoutAct_,
             annotRectAct_,
             annotArrowAct_,
             annotInkAct_,
             exportAnnotsAct_,
             noteAct_,
             annotUndoAct_,
             annotRedoAct_,
             annotSaveAct_,
             annotSaveAsAct_,
             signStampAct_,
             formHighlightAct_,
             annotManagerAct_,
             addBookmarkAct_,
             searchAct_,
             findNextAct_,
             findPrevAct_,
             rotateCcwAct_,
             rotateCwAct_,
             backViewAct_,
             forwardViewAct_,
             zoomInAct_,
             zoomOutAct_,
             zoomInFineAct_,
             zoomOutFineAct_,
             fitWidthAct_,
             fitPageAct_,
             actualSizeAct_,
             twoPageAct_,
             scrollModeRibbonAct_,
             sidebarCycleAct_,
             rulersAct_,
             gridAct_,
             splitNoneAct_,
             splitHorizAct_,
             splitVertAct_,
             visualDiffAct_,
             sanitizeAct_,
             presentationAct_,
             gotoPageAct_,
             nextAct_,
             prevAct_,
             selectToolAct_,
             handAct_,
             favAct_,
         }) {
        if (act) {
            act->setEnabled(false);
        }
    }
}

void MainWindow::syncToolbar() {
    ReaderTab* tab = currentTab();
    const bool onDoc = (stack_->currentWidget() == tabs_);
    const bool inEditor = onDoc && tab && tab->isEditing();
    const bool hasDoc = tab && tab->canvas()->hasDocument();

    if (captionTabBar_) captionTabBar_->setVisible(!presentationActive_);
    if (menuBar_) menuBar_->setVisible(!inEditor && !presentationActive_);
    commandBar_->setVisible(onDoc && !inEditor && !commandBarUserHidden_ && !presentationActive_);
    if (sessionRestoreBanner_) {
        sessionRestoreBanner_->setVisible(!inEditor && !presentationActive_ && !pendingRestoreSession_.tabs.isEmpty());
    }
    statusBar()->setVisible(onDoc && !inEditor && !presentationActive_);
    if (commandBarToggleAct_) {
        commandBarToggleAct_->blockSignals(true);
        commandBarToggleAct_->setChecked(!commandBarUserHidden_);
        commandBarToggleAct_->blockSignals(false);
    }

    setReaderActionsForEditorMode(inEditor);

    if (inEditor) {
        const int idx = tabs_->indexOf(tab);
        if (idx >= 0) {
            tabs_->setTabText(idx, tab->tabTitle(settings_.tabBadgeMode()));
            tabs_->setTabToolTip(idx, QDir::toNativeSeparators(tab->displayPath()));
        }
        setWindowTitle(tab->embeddedEditor()->windowTitle());
        if (!tab->embeddedEditor()->isAncestorOf(QApplication::focusWidget())) {
            tab->embeddedEditor()->setFocus(Qt::OtherFocusReason);
        }
        return;
    }

    openLocationAct_->setEnabled(tab && !tab->displayPath().isEmpty());
    closeTabAct_->setEnabled(onDoc && tabs_->count() > 0);
    if (printAct_) {
        printAct_->setEnabled(hasDoc);
    }
    if (shareAct_) {
        shareAct_->setEnabled(hasDoc && tab && !tab->displayPath().isEmpty() &&
                              QFileInfo::exists(tab->displayPath()));
    }
    const bool pdfaProtected = tab && tab->isPdfAProtected();
    const bool nonPdfDoc = tab && (tab->isHwpx() || tab->isEpub());
    const bool nonHwpxPdf = hasDoc && tab && !nonPdfDoc && !isEditorBlocked();
    const bool editablePdf = nonHwpxPdf && !pdfaProtected;
    if (openEditorAct_) openEditorAct_->setEnabled(hasDoc && !isEditorBlocked() && !(tab && tab->isEpub()));
    if (pageOrganizerAct_) pageOrganizerAct_->setEnabled(editablePdf);
    if (fullOcrAct_) fullOcrAct_->setEnabled(editablePdf);
    if (compressPdfAct_) compressPdfAct_->setEnabled(!isEditorBlocked() && hasDoc && tab && !nonPdfDoc);
    if (exportAct_) exportAct_->setEnabled(!isEditorBlocked() && hasDoc && tab && !tab->isEpub() && tab->canvas()->pageCount() > 0);
    if (imagesToPdfAct_) imagesToPdfAct_->setEnabled(!isEditorBlocked());
    copyAct_->setEnabled(hasDoc || qobject_cast<QLineEdit*>(QApplication::focusWidget()) != nullptr);
    if (copyReadingOrderAct_) copyReadingOrderAct_->setEnabled(hasDoc);
    if (highlightAct_) highlightAct_->setEnabled(editablePdf);
    if (highlightNoteAct_) highlightNoteAct_->setEnabled(editablePdf);
    if (underlineAct_) underlineAct_->setEnabled(editablePdf);
    if (strikeoutAct_) strikeoutAct_->setEnabled(editablePdf);
    if (annotRectAct_) annotRectAct_->setEnabled(editablePdf);
    if (annotArrowAct_) annotArrowAct_->setEnabled(editablePdf);
    if (annotInkAct_) annotInkAct_->setEnabled(editablePdf);
    if (exportAnnotsAct_) exportAnnotsAct_->setEnabled(hasDoc && tab && !nonPdfDoc);
    if (noteAct_) noteAct_->setEnabled(editablePdf);
    if (sanitizeAct_) sanitizeAct_->setEnabled(editablePdf && !isEditorBlocked());
    if (visualDiffAct_) visualDiffAct_->setEnabled(!embeddedMode_);
    if (splitNoneAct_) splitNoneAct_->setEnabled(hasDoc);
    if (splitHorizAct_) splitHorizAct_->setEnabled(hasDoc);
    if (splitVertAct_) splitVertAct_->setEnabled(hasDoc);
    if (annotUndoAct_) annotUndoAct_->setEnabled(editablePdf && tab->canUndoReaderAnnotation());
    if (annotRedoAct_) annotRedoAct_->setEnabled(editablePdf && tab->canRedoReaderAnnotation());
    if (annotSaveAct_) annotSaveAct_->setEnabled(editablePdf && tab->hasUnsavedAnnotations());
    if (annotSaveAsAct_) annotSaveAsAct_->setEnabled(hasDoc && tab);
    if (signStampAct_) signStampAct_->setEnabled(editablePdf);
    if (formHighlightAct_) {
        formHighlightAct_->setEnabled(hasDoc && tab && !nonPdfDoc);
        if (tab) {
            formHighlightAct_->blockSignals(true);
            formHighlightAct_->setChecked(tab->isFormHighlightEnabled());
            formHighlightAct_->blockSignals(false);
        }
    }
    if (annotManagerAct_) {
        annotManagerAct_->setEnabled(
            hasDoc && tab && !tab->isEpub() &&
            (!tab->isHwpx() || tab->displayPath().endsWith(QStringLiteral(".hwpx"), Qt::CaseInsensitive)));
    }
    if (addBookmarkAct_) addBookmarkAct_->setEnabled(editablePdf || (hasDoc && tab && tab->isEpub()));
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
                ? trKo("페이지별 보기 (한 페이지씩) — 클릭하여 연속 스크롤로 전환")
                : trKo("연속 스크롤 (부드럽게 연결) — 클릭하여 페이지별 보기로 전환"));
    }
    selectToolAct_->setEnabled(hasDoc);
    handAct_->setEnabled(hasDoc);
    searchAct_->setEnabled(hasDoc);
    findNextAct_->setEnabled(hasDoc);
    findPrevAct_->setEnabled(hasDoc);
    favAct_->setEnabled(tab && !tab->displayPath().isEmpty());
    sidebarRibbonBtn_->setEnabled(hasDoc);
    if (annotRibbonBtn_) annotRibbonBtn_->setEnabled(hasDoc && tab && !tab->isEpub() && !tab->isHwpx());
    syncAnnotRibbonBar();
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
        if (pageTotalLabel_) pageTotalLabel_->setText(trKo(" 변환 중 "));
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
    syncAnnotRibbonBar();
}

namespace {

QIcon makeAnnotRibbonToggleIcon(bool expanded, const QColor& activeColor, bool dark) {
    QPixmap pm(56, 40); // 2x crisp icon for 28x20 slot
    pm.fill(Qt::transparent);
    pm.setDevicePixelRatio(2.0);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    const QColor fg = dark ? QColor(QStringLiteral("#ececec")) : QColor(QStringLiteral("#2b2b2b"));
    const QIcon pen = fluentIcon(QStringLiteral("annotate"), fg, 16);
    pen.paint(&p, QRect(1, 1, 16, 15));
    // Active color bar under the pen glyph
    p.setPen(Qt::NoPen);
    p.setBrush(activeColor.isValid() ? activeColor : QColor(QStringLiteral("#dc2626")));
    p.drawRoundedRect(QRectF(2.0, 16.5, 14.0, 2.5), 1.2, 1.2);
    // Right-side expand/collapse chevron
    QPen chevPen(fg, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(chevPen);
    p.setBrush(Qt::NoBrush);
    if (expanded) {
        p.drawLine(QPointF(20.0, 11.5), QPointF(23.0, 8.5));
        p.drawLine(QPointF(23.0, 8.5), QPointF(26.0, 11.5));
    } else {
        p.drawLine(QPointF(20.0, 8.5), QPointF(23.0, 11.5));
        p.drawLine(QPointF(23.0, 11.5), QPointF(26.0, 8.5));
    }
    p.end();
    return QIcon(pm);
}

QIcon makeColorSwatchIcon(const QColor& col, bool selected, bool dark) {
    QPixmap pm(36, 36);
    pm.fill(Qt::transparent);
    pm.setDevicePixelRatio(2.0);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    if (selected) {
        p.setPen(QPen(dark ? QColor(QStringLiteral("#60b4ff")) : QColor(QStringLiteral("#0f6cbd")), 1.8));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(QRectF(1.5, 1.5, 15.0, 15.0));
    }
    p.setPen(QPen(dark ? QColor(255, 255, 255, 55) : QColor(0, 0, 0, 45), 0.8));
    p.setBrush(col);
    p.drawEllipse(QRectF(3.5, 3.5, 11.0, 11.0));
    p.end();
    return QIcon(pm);
}

QString formatStrokeWidthLabel(int halfPt) {
    const double pt = halfPt * 0.5;
    return (halfPt % 2 == 0)
        ? QStringLiteral("%1pt").arg(halfPt / 2)
        : QStringLiteral("%1pt").arg(pt, 0, 'f', 1);
}

QString annotKindDisplayName(const QString& kind) {
    if (kind == QLatin1String("highlight")) return trKo("하이라이트");
    if (kind == QLatin1String("underline")) return trKo("밑줄");
    if (kind == QLatin1String("strikeout")) return trKo("취소선");
    if (kind == QLatin1String("note")) return trKo("메모");
    if (kind == QLatin1String("square") || kind == QLatin1String("circle")) return trKo("사각형");
    if (kind == QLatin1String("line")) return trKo("화살표");
    if (kind == QLatin1String("ink")) return trKo("자유 필기");
    return trKo("주석");
}

bool annotKindHasStrokeWidth(const QString& kind) {
    return kind == QLatin1String("square") || kind == QLatin1String("circle") ||
           kind == QLatin1String("line") || kind == QLatin1String("ink") ||
           kind == QLatin1String("freetext");
}

} // namespace

void MainWindow::applyAnnotStyleChange(
    const QColor& color, double widthPt, double opacity,
    bool changeColor, bool changeWidth, bool changeOpacity) {
    ReaderTab* tab = currentTab();
    if (!tab || tab->isEpub() || tab->isHwpx()) return;
    if (tab->hasSelectedAnnotation()) {
        const PdfAnnot sel = tab->selectedAnnotation();
        const AnnotStyle fallback = settings_.annotStyle(sel.type);
        const QColor finalColor = changeColor ? color : (sel.color.isValid() ? sel.color : QColor(fallback.color));
        const double finalWidth = changeWidth ? widthPt : (sel.borderWidth > 0.0f ? sel.borderWidth : fallback.width);
        const double finalOpacity = changeOpacity ? opacity : (sel.opacity > 0.0f ? sel.opacity : fallback.opacity);
        tab->updateSelectedAnnotStyle(finalColor, finalWidth, finalOpacity);
    } else {
        AnnotStyle st = settings_.annotStyle(annotActiveStyleKind_);
        if (changeColor && color.isValid()) st.color = color.name().toLower();
        if (changeWidth) st.width = widthPt;
        if (changeOpacity) st.opacity = opacity;
        tab->applyAnnotStyleForKind(annotActiveStyleKind_, st);
    }
    syncAnnotRibbonBar();
}

void MainWindow::syncAnnotRibbonBar() {
    if (!annotRibbonBar_ || !annotRibbonBtn_ || !stack_ || !tabs_) return;
    ReaderTab* tab = currentTab();
    const bool onDoc = (stack_->currentWidget() == tabs_);
    const bool inEditor = onDoc && tab && tab->isEditing();
    const bool hasDoc = tab && tab->canvas() && tab->canvas()->hasDocument();
    const bool editable = onDoc && !inEditor && hasDoc && !tab->isEpub() && !tab->isHwpx() &&
                          !tab->isPdfAProtected() && !isEditorBlocked();
    const Dx12Canvas::EditOverlayMode drawMode = tab ? tab->activeAnnotDrawMode() : Dx12Canvas::EditOverlayMode::None;
    const bool isDrawing = (drawMode == Dx12Canvas::EditOverlayMode::DrawAnnotRect ||
                            drawMode == Dx12Canvas::EditOverlayMode::DrawAnnotArrow ||
                            drawMode == Dx12Canvas::EditOverlayMode::DrawAnnotInk);
    const bool hasSel = tab && tab->hasSelectedAnnotation();
    if (!isDrawing && !hasSel) {
        annotRibbonAutoExpanded_ = false;
    } else {
        annotRibbonAutoExpanded_ = true;
    }
    const bool showBar = onDoc && !inEditor && !commandBarUserHidden_ && !presentationActive_ &&
                         hasDoc && !tab->isEpub() && !tab->isHwpx() &&
                         (annotRibbonUserExpanded_ || annotRibbonAutoExpanded_);
    annotRibbonBar_->setVisible(showBar);

    QString kind = annotActiveStyleKind_;
    QColor curColor;
    double curWidth = 2.0;
    double curOpacity = 1.0;
    if (hasSel) {
        const PdfAnnot sel = tab->selectedAnnotation();
        kind = sel.type;
        annotActiveStyleKind_ = kind;
        const AnnotStyle def = settings_.annotStyle(kind);
        curColor = sel.color.isValid() ? sel.color : QColor(def.color);
        curWidth = sel.borderWidth > 0.0f ? static_cast<double>(sel.borderWidth) : def.width;
        curOpacity = sel.opacity > 0.0f ? static_cast<double>(sel.opacity) : def.opacity;
    } else {
        if (drawMode == Dx12Canvas::EditOverlayMode::DrawAnnotRect) kind = QStringLiteral("square");
        else if (drawMode == Dx12Canvas::EditOverlayMode::DrawAnnotArrow) kind = QStringLiteral("line");
        else if (drawMode == Dx12Canvas::EditOverlayMode::DrawAnnotInk) kind = QStringLiteral("ink");
        annotActiveStyleKind_ = kind;
        const AnnotStyle st = settings_.annotStyle(kind);
        curColor = QColor(st.color);
        curWidth = st.width;
        curOpacity = st.opacity;
    }
    if (!curColor.isValid()) curColor = QColor(QStringLiteral("#dc2626"));

    annotRibbonBtn_->blockSignals(true);
    annotRibbonBtn_->setChecked(showBar);
    annotRibbonBtn_->setIcon(makeAnnotRibbonToggleIcon(showBar, curColor, darkTheme_));
    annotRibbonBtn_->blockSignals(false);

    if (annotRectBarBtn_) {
        annotRectBarBtn_->setEnabled(editable);
        annotRectBarBtn_->blockSignals(true);
        annotRectBarBtn_->setChecked(drawMode == Dx12Canvas::EditOverlayMode::DrawAnnotRect);
        annotRectBarBtn_->blockSignals(false);
    }
    if (annotArrowBarBtn_) {
        annotArrowBarBtn_->setEnabled(editable);
        annotArrowBarBtn_->blockSignals(true);
        annotArrowBarBtn_->setChecked(drawMode == Dx12Canvas::EditOverlayMode::DrawAnnotArrow);
        annotArrowBarBtn_->blockSignals(false);
    }
    if (annotInkBarBtn_) {
        annotInkBarBtn_->setEnabled(editable);
        annotInkBarBtn_->blockSignals(true);
        annotInkBarBtn_->setChecked(drawMode == Dx12Canvas::EditOverlayMode::DrawAnnotInk);
        annotInkBarBtn_->blockSignals(false);
    }
    if (annotStyleBadge_) {
        const QString name = annotKindDisplayName(kind);
        annotStyleBadge_->setText(hasSel ? trKo("선택됨: %1").arg(name) : name);
    }

    const QString curHex = curColor.name().toLower();
    for (QToolButton* sw : annotColorBtns_) {
        const QString hex = sw->property("annotHex").toString().toLower();
        const bool sel = (hex == curHex);
        sw->setEnabled(editable);
        sw->blockSignals(true);
        sw->setChecked(sel);
        sw->setIcon(makeColorSwatchIcon(QColor(hex), sel, darkTheme_));
        sw->blockSignals(false);
    }
    if (annotCustomColorBtn_) annotCustomColorBtn_->setEnabled(editable);

    const bool hasStroke = annotKindHasStrokeWidth(kind);
    if (annotWidthSep_) annotWidthSep_->setVisible(hasStroke);
    if (annotWidthAction_) annotWidthAction_->setVisible(hasStroke);
    if (annotWidthSlider_) {
        annotWidthSlider_->setEnabled(editable && hasStroke);
        if (!annotWidthSlider_->isSliderDown()) {
            const int halfPt = std::clamp(qRound(curWidth * 2.0), 1, 24);
            annotWidthCommitted_ = halfPt;
            annotWidthSlider_->blockSignals(true);
            annotWidthSlider_->setValue(halfPt);
            annotWidthSlider_->blockSignals(false);
            if (annotWidthValueLabel_) annotWidthValueLabel_->setText(formatStrokeWidthLabel(halfPt));
        }
    }
    if (annotOpacitySlider_) {
        annotOpacitySlider_->setEnabled(editable);
        if (!annotOpacitySlider_->isSliderDown()) {
            const int pct = std::clamp(qRound(curOpacity * 100.0), 10, 100);
            annotOpacityCommitted_ = pct;
            annotOpacitySlider_->blockSignals(true);
            annotOpacitySlider_->setValue(pct);
            annotOpacitySlider_->blockSignals(false);
            if (annotOpacityValueLabel_) annotOpacityValueLabel_->setText(QStringLiteral("%1%").arg(pct));
        }
    }
    if (annotSelNoteBtn_) {
        annotSelNoteBtn_->setVisible(hasSel && editable);
    }
    if (annotSelDeleteBtn_) {
        annotSelDeleteBtn_->setVisible(hasSel && editable);
    }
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

    // 1b. Runtime QMenuBar duplicate audit (pointers, shortcuts, non-group labels)
    {
        QJsonArray dupPtrs;
        QJsonArray dupShortcuts;
        QJsonArray dupLabels;
        QSet<QAction*> seenPtrs;
        QHash<QString, QAction*> seenShortcuts;
        QHash<QString, QString> seenLabels;
        std::function<void(QMenu*, const QString&)> walkMenu = [&](QMenu* menu, const QString& pathPrefix) {
            if (!menu || menu == recentMenu_ || menu == favMenu_ || menu == ribbonMenu_) return;
            for (QAction* act : menu->actions()) {
                if (!act || act->isSeparator()) continue;
                const QString cleanText = act->text().remove(QLatin1Char('&')).trimmed();
                const QString fullPath = pathPrefix.isEmpty()
                                             ? cleanText
                                             : (pathPrefix + QStringLiteral(" > ") + cleanText);
                if (QMenu* sub = act->menu()) {
                    walkMenu(sub, fullPath);
                    continue;
                }
                const bool firstPtr = !seenPtrs.contains(act);
                if (!firstPtr) {
                    dupPtrs.append(fullPath);
                } else {
                    seenPtrs.insert(act);
                }
                const QString sc = act->shortcut().toString(QKeySequence::PortableText);
                if (!sc.isEmpty() && firstPtr) {
                    if (seenShortcuts.contains(sc)) {
                        dupShortcuts.append(sc + QStringLiteral(": ") + fullPath);
                    } else {
                        seenShortcuts.insert(sc, act);
                    }
                }
                if (!cleanText.isEmpty() && act->actionGroup() == nullptr && firstPtr) {
                    if (seenLabels.contains(cleanText)) {
                        dupLabels.append(cleanText + QStringLiteral(" (") +
                                         seenLabels.value(cleanText) + QStringLiteral(" | ") +
                                         fullPath + QStringLiteral(")"));
                    } else {
                        seenLabels.insert(cleanText, fullPath);
                    }
                }
            }
        };
        if (menuBar_) {
            for (QAction* top : menuBar_->actions()) {
                if (QMenu* m = top ? top->menu() : nullptr) {
                    walkMenu(m, top->text().remove(QLatin1Char('&')).trimmed());
                }
            }
        }
        out.insert(QStringLiteral("duplicateMenuActionPtrs"), dupPtrs);
        out.insert(QStringLiteral("duplicateMenuShortcuts"), dupShortcuts);
        out.insert(QStringLiteral("duplicateMenuLabels"), dupLabels);
    }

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
    int renderedFilteredThumbs = 0;
    int searchCurrentPage = -1;
    int unfilteredThumbCount = 0;
    if (tab) {
        // Rapidly supersede an earlier query to verify stale-search cancellation.
        tab->runSearchForSmoke(QStringLiteral("Page 1"));
        tab->runSearchForSmoke(QStringLiteral("Page 2"));
        for (int i = 0; i < 60 && tab->searchHitCount() == 0; ++i) {
            pump(50);
        }
        hitCount = tab->searchHitCount();
        searchCurrentPage = tab->canvas() ? tab->canvas()->currentPage() : -1;
        // Search defaults to filtered red-box thumbnail mode automatically and renders them.
        for (int i = 0; i < 60 && tab->renderedVisibleThumbnailCount() == 0; ++i) {
            pump(50);
        }
        filteredThumbCount = tab->visibleThumbnailCount();
        renderedFilteredThumbs = tab->renderedVisibleThumbnailCount();
        tab->closeSearch();
        pump(50);
        unfilteredThumbCount = tab->visibleThumbnailCount();
    }
    out.insert(QStringLiteral("searchHitCount"), hitCount);
    out.insert(QStringLiteral("searchCurrentPage"), searchCurrentPage);
    out.insert(QStringLiteral("filteredThumbCount"), filteredThumbCount);
    out.insert(QStringLiteral("renderedFilteredThumbs"), renderedFilteredThumbs);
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
