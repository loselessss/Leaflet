#include "main_window.h"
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
#include <initializer_list>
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
#include <QDoubleSpinBox>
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

QString readTextAsset(const QString& relativePath) {
    const QString path = findAssetPath(relativePath);
    if (path.isEmpty()) return {};
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(f.readAll());
}

QString readTextAssetFirst(std::initializer_list<const char*> relativePaths) {
    for (const char* rel : relativePaths) {
        const QString text = readTextAsset(QString::fromLatin1(rel));
        if (!text.isEmpty()) return text;
    }
    return {};
}

QString formatCacheBytes(qint64 bytes) {
    if (bytes <= 0) return QStringLiteral("0 B");
    const double b = static_cast<double>(bytes);
    if (bytes < 1024LL) return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024LL * 1024LL) return QStringLiteral("%1 KB").arg(b / 1024.0, 0, 'f', 1);
    if (bytes < 1024LL * 1024LL * 1024LL) return QStringLiteral("%1 MB").arg(b / (1024.0 * 1024.0), 0, 'f', 1);
    return QStringLiteral("%1 GB").arg(b / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
}

QStringList sceneCacheFilePaths(const QString& dbPath) {
    if (dbPath.isEmpty()) return {};
    return {
        dbPath,
        dbPath + QStringLiteral("-wal"),
        dbPath + QStringLiteral("-shm"),
        dbPath + QStringLiteral("-journal"),
    };
}

} // namespace

qint64 MainWindow::computeDiskCacheBytes() const {
    qint64 total = 0;
    for (const QString& fp : sceneCacheFilePaths(settings_.sceneCacheDbPath())) {
        const QFileInfo fi(fp);
        if (fi.exists() && fi.isFile()) {
            total += fi.size();
        }
    }
    const QString previewDir = settings_.homePreviewCacheDir();
    if (!previewDir.isEmpty()) {
        QDir dir(previewDir);
        if (dir.exists()) {
            const QFileInfoList entries = dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
            for (const QFileInfo& fi : entries) {
                total += fi.size();
            }
        }
    }
    return total;
}

qint64 MainWindow::clearAllCaches() {
    if (sceneService_) {
        sceneService_->stopWorkers();
    }
    qint64 freed = 0;
    for (const QString& fp : sceneCacheFilePaths(settings_.sceneCacheDbPath())) {
        const QFileInfo fi(fp);
        if (fi.exists() && fi.isFile()) {
            const qint64 sz = fi.size();
            if (QFile::remove(fp)) {
                freed += sz;
            }
        }
    }
    const QString previewDir = settings_.homePreviewCacheDir();
    if (!previewDir.isEmpty()) {
        QDir dir(previewDir);
        if (dir.exists()) {
            const QFileInfoList entries = dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
            for (const QFileInfo& fi : entries) {
                const qint64 sz = fi.size();
                if (QFile::remove(fi.absoluteFilePath())) {
                    freed += sz;
                }
            }
        }
    }
    if (homePage_) {
        homePage_->clearPreviewCache();
    }
    if (tabs_) {
        for (int i = 0; i < tabs_->count(); ++i) {
            if (auto* tab = qobject_cast<ReaderTab*>(tabs_->widget(i))) {
                if (tab->canvas()) {
                    tab->canvas()->clearRenderCache();
                }
                if (tab->secondaryCanvas()) {
                    tab->secondaryCanvas()->clearRenderCache();
                }
            }
        }
    }
    return freed;
}

void MainWindow::showPreferencesDialog() {
    QDialog dlg(this);
    dlg.setWindowTitle(trKo("Leaflet 환경설정"));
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
    auto* viewGroup = new QGroupBox(trKo("보기 및 읽기"), body);
    auto* viewForm = new QFormLayout(viewGroup);
    viewForm->setSpacing(10);

    auto* themeCombo = new QComboBox(viewGroup);
    themeCombo->addItem(trKo("Windows 설정 따름"), QStringLiteral("system"));
    themeCombo->addItem(trKo("라이트 모드"), QStringLiteral("light"));
    themeCombo->addItem(trKo("다크 모드 (문서 포함)"), QStringLiteral("dark"));
    themeCombo->addItem(trKo("다크 모드 (문서 제외)"), QStringLiteral("dark_ui"));
    const QString curTheme = settings_.themeMode();
    const QString curThemeChoice = (curTheme == QStringLiteral("dark") && !settings_.documentNight())
                                       ? QStringLiteral("dark_ui")
                                       : curTheme;
    const int themeIdx = themeCombo->findData(curThemeChoice);
    themeCombo->setCurrentIndex(themeIdx >= 0 ? themeIdx : 0);
    viewForm->addRow(trKo("테마"), themeCombo);

    auto* scrollCombo = new QComboBox(viewGroup);
    scrollCombo->addItem(trKo("연속 스크롤 (부드럽게 연결)"), QStringLiteral("continuous"));
    scrollCombo->addItem(trKo("페이지별 보기 (한 페이지씩)"), QStringLiteral("single"));
    scrollCombo->setCurrentIndex(settings_.pageScrollMode() == QStringLiteral("single") ? 1 : 0);
    viewForm->addRow(trKo("페이지 넘김 방식"), scrollCombo);

    auto* sidebarCombo = new QComboBox(viewGroup);
    sidebarCombo->addItem(trKo("페이지 미리보기"), QStringLiteral("thumbnails"));
    sidebarCombo->addItem(trKo("책갈피"), QStringLiteral("bookmarks"));
    sidebarCombo->addItem(trKo("표시 안 함"), QStringLiteral("none"));
    const int sbIdx = sidebarCombo->findData(settings_.sidebarMode());
    sidebarCombo->setCurrentIndex(sbIdx >= 0 ? sbIdx : 0);
    viewForm->addRow(trKo("왼쪽 패널 기본값"), sidebarCombo);

    auto* badgeCombo = new QComboBox(viewGroup);
    badgeCombo->addItem(trKo("색 공간 / 렌더러 (RGB/GPU, CMYK/GPU)"), QStringLiteral("color_device"));
    badgeCombo->addItem(trKo("색 공간만 (RGB, CMYK)"), QStringLiteral("color"));
    badgeCombo->addItem(trKo("렌더러만 (GPU, CPU)"), QStringLiteral("device"));
    badgeCombo->addItem(trKo("모드 / 렌더러 (읽기/GPU)"), QStringLiteral("mode_device"));
    badgeCombo->addItem(trKo("끄기"), QStringLiteral("none"));
    const int badgeIdx = badgeCombo->findData(settings_.tabBadgeMode());
    badgeCombo->setCurrentIndex(badgeIdx >= 0 ? badgeIdx : 0);
    viewForm->addRow(trKo("탭 상태 표시"), badgeCombo);
    bodyLayout->addWidget(viewGroup);

    // 1b. 화면 크기 및 1:1 실제 크기 보정 (모니터별 자동 감지 + 수동 보정)
    auto* displayGroup = new QGroupBox(trKo("화면 크기 및 1:1 실제 크기 보정"), body);
    auto* displayForm = new QFormLayout(displayGroup);
    displayForm->setSpacing(10);

    QHash<QString, DisplayCalibration> editedCalibrations = settings_.displayCalibrations();
    const QList<QScreen*> allScreens = QGuiApplication::screens();
    QScreen* currentWinScreen = screen() ? screen() : QGuiApplication::primaryScreen();

    auto* monitorCombo = new QComboBox(displayGroup);
    monitorCombo->setObjectName(QStringLiteral("displayMonitorCombo"));
    int initialMonitorIdx = 0;
    for (int i = 0; i < allScreens.size(); ++i) {
        QScreen* scr = allScreens.at(i);
        const QString key = Dx12Canvas::monitorCalibrationKey(scr);
        const auto info = Dx12Canvas::inspectScreenDisplay(scr);
        const QString model = scr->model().trimmed().isEmpty() ? scr->name().trimmed() : scr->model().trimmed();
        const QString curTag = (scr == currentWinScreen) ? trKo(" (현재 창)") : QString();
        const QString label = trKo("모니터 %1%2 · %3 (%4 × %5)")
                                  .arg(i + 1)
                                  .arg(curTag, model)
                                  .arg(qRound(info.physWpx))
                                  .arg(qRound(info.physHpx));
        monitorCombo->addItem(label, key);
        if (scr == currentWinScreen) initialMonitorIdx = i;
    }
    if (!allScreens.isEmpty()) {
        monitorCombo->setCurrentIndex(initialMonitorIdx);
    }
    displayForm->addRow(trKo("대상 모니터"), monitorCombo);

    auto* detectedDisplayLabel = new QLabel(displayGroup);
    detectedDisplayLabel->setProperty("role", QStringLiteral("secondary"));
    detectedDisplayLabel->setWordWrap(true);
    displayForm->addRow(QString(), detectedDisplayLabel);

    auto* manualDisplayCheck = new QCheckBox(
        trKo("수동 보정 사용 (Windows 감지 값이 부정확할 때)"), displayGroup);
    manualDisplayCheck->setObjectName(QStringLiteral("displayManualCheck"));
    displayForm->addRow(trKo("보정 방식"), manualDisplayCheck);

    auto* manualDisplayRow = new QWidget(displayGroup);
    auto* manualDisplayLayout = new QHBoxLayout(manualDisplayRow);
    manualDisplayLayout->setContentsMargins(0, 0, 0, 0);
    manualDisplayLayout->setSpacing(8);

    auto* displayInchSpin = new QDoubleSpinBox(manualDisplayRow);
    displayInchSpin->setObjectName(QStringLiteral("displayInchSpin"));
    displayInchSpin->setRange(6.0, 120.0);
    displayInchSpin->setSingleStep(0.1);
    displayInchSpin->setDecimals(1);
    displayInchSpin->setSuffix(trKo(" 인치"));

    auto* displayAspectCombo = new QComboBox(manualDisplayRow);
    displayAspectCombo->setObjectName(QStringLiteral("displayAspectCombo"));
    displayAspectCombo->addItem(trKo("자동 (해상도 기준)"), QStringLiteral("auto"));
    displayAspectCombo->addItem(QStringLiteral("16:9"), QStringLiteral("16:9"));
    displayAspectCombo->addItem(QStringLiteral("16:10"), QStringLiteral("16:10"));
    displayAspectCombo->addItem(QStringLiteral("21:9"), QStringLiteral("21:9"));
    displayAspectCombo->addItem(QStringLiteral("32:9"), QStringLiteral("32:9"));
    displayAspectCombo->addItem(QStringLiteral("3:2"), QStringLiteral("3:2"));
    displayAspectCombo->addItem(QStringLiteral("4:3"), QStringLiteral("4:3"));

    manualDisplayLayout->addWidget(displayInchSpin);
    manualDisplayLayout->addWidget(displayAspectCombo, 1);
    displayForm->addRow(trKo("대각선 / 비율"), manualDisplayRow);

    auto* effectiveDpiLabel = new QLabel(displayGroup);
    effectiveDpiLabel->setProperty("role", QStringLiteral("secondary"));
    displayForm->addRow(QString(), effectiveDpiLabel);

    bool loadingMonitorUi = false;
    auto selectedScreenObj = [&]() -> QScreen* {
        const int idx = monitorCombo->currentIndex();
        return (idx >= 0 && idx < allScreens.size()) ? allScreens.at(idx) : currentWinScreen;
    };
    auto updateEffectiveDpiReadout = [&]() {
        QScreen* scr = selectedScreenObj();
        if (!scr) {
            effectiveDpiLabel->clear();
            return;
        }
        const QString key = Dx12Canvas::monitorCalibrationKey(scr);
        const auto info = Dx12Canvas::inspectScreenDisplay(scr);
        const auto it = editedCalibrations.constFind(key);
        const double effDpi = Dx12Canvas::computeEffectivePhysicalDpi(
            scr, (it != editedCalibrations.constEnd()) ? &it.value() : nullptr);
        const double zoomPct = std::clamp((effDpi / info.dpr) / 72.0, 0.5, 4.0) * 100.0;
        effectiveDpiLabel->setText(
            trKo("적용 밀도: %1 PPI · 실제 크기(100%) 배율: %2%")
                .arg(effDpi, 0, 'f', 1)
                .arg(zoomPct, 0, 'f', 1));
    };
    auto loadSelectedMonitorUi = [&]() {
        loadingMonitorUi = true;
        QScreen* scr = selectedScreenObj();
        if (!scr) {
            detectedDisplayLabel->setText(trKo("연결된 모니터 정보를 읽을 수 없습니다."));
            manualDisplayCheck->setEnabled(false);
            manualDisplayRow->setEnabled(false);
            effectiveDpiLabel->clear();
            loadingMonitorUi = false;
            return;
        }
        manualDisplayCheck->setEnabled(true);
        const QString key = Dx12Canvas::monitorCalibrationKey(scr);
        const auto info = Dx12Canvas::inspectScreenDisplay(scr);
        if (info.hasValidEdid) {
            detectedDisplayLabel->setText(
                trKo("Windows 자동 감지: %1인치 (%2) · %3 × %4 (%5%) · %6 PPI")
                    .arg(info.edidDiagonalInches, 0, 'f', 1)
                    .arg(info.detectedAspect)
                    .arg(qRound(info.physWpx))
                    .arg(qRound(info.physHpx))
                    .arg(qRound(info.dpr * 100.0))
                    .arg(info.edidDpi, 0, 'f', 1));
        } else {
            const double fallbackDpi = scr->logicalDotsPerInch() * info.dpr;
            detectedDisplayLabel->setText(
                trKo("Windows 자동 감지: 화면 크기 정보 없음 · %1 × %2 (%3%) · 기본 %4 PPI")
                    .arg(qRound(info.physWpx))
                    .arg(qRound(info.physHpx))
                    .arg(qRound(info.dpr * 100.0))
                    .arg(fallbackDpi, 0, 'f', 1));
        }
        const auto it = editedCalibrations.constFind(key);
        const bool isManual = (it != editedCalibrations.constEnd() && it.value().manual);
        manualDisplayCheck->setChecked(isManual);
        manualDisplayRow->setEnabled(isManual);
        displayInchSpin->setValue(
            isManual ? it.value().diagonalInches
                     : (info.hasValidEdid ? std::clamp(info.edidDiagonalInches, 6.0, 120.0) : 24.0));
        const QString ratio = isManual ? it.value().aspectRatio : QStringLiteral("auto");
        const int rIdx = displayAspectCombo->findData(ratio);
        displayAspectCombo->setCurrentIndex(rIdx >= 0 ? rIdx : 0);
        updateEffectiveDpiReadout();
        loadingMonitorUi = false;
    };
    auto saveSelectedMonitorUi = [&]() {
        if (loadingMonitorUi) return;
        QScreen* scr = selectedScreenObj();
        if (!scr) return;
        const QString key = Dx12Canvas::monitorCalibrationKey(scr);
        const bool isManual = manualDisplayCheck->isChecked();
        manualDisplayRow->setEnabled(isManual);
        if (isManual) {
            DisplayCalibration cal;
            cal.manual = true;
            cal.diagonalInches = displayInchSpin->value();
            cal.aspectRatio = displayAspectCombo->currentData().toString();
            editedCalibrations.insert(key, cal);
        } else {
            editedCalibrations.remove(key);
        }
        updateEffectiveDpiReadout();
    };
    connect(monitorCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dlg,
            [&](int) { loadSelectedMonitorUi(); });
    connect(manualDisplayCheck, &QCheckBox::toggled, &dlg,
            [&](bool) { saveSelectedMonitorUi(); });
    connect(displayInchSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), &dlg,
            [&](double) { saveSelectedMonitorUi(); });
    connect(displayAspectCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dlg,
            [&](int) { saveSelectedMonitorUi(); });
    loadSelectedMonitorUi();
    bodyLayout->addWidget(displayGroup);

    // 2. 화면 렌더러 및 성능
    auto* perfGroup = new QGroupBox(trKo("화면 렌더러 및 성능"), body);
    auto* perfForm = new QFormLayout(perfGroup);
    perfForm->setSpacing(10);

    auto* backendCombo = new QComboBox(perfGroup);
    backendCombo->addItem(trKo("자동 (권장)"), QStringLiteral("auto"));
    backendCombo->addItem(QStringLiteral("GPU"), QStringLiteral("gpu"));
    backendCombo->addItem(QStringLiteral("CPU"), QStringLiteral("cpu"));
    const int beIdx = backendCombo->findData(settings_.renderBackend());
    backendCombo->setCurrentIndex(beIdx >= 0 ? beIdx : 0);
    perfForm->addRow(trKo("화면 렌더러"), backendCombo);

    auto* diagCheck = new QCheckBox(trKo("상태 표시줄에 렌더링 경로 및 폴백 사유 표시"), perfGroup);
    diagCheck->setChecked(settings_.renderDiagnostics());
    perfForm->addRow(trKo("렌더링 진단"), diagCheck);

    auto* renderCacheCombo = new QComboBox(perfGroup);
    renderCacheCombo->addItem(trKo("자동 (기본값)"), 0);
    renderCacheCombo->addItem(QStringLiteral("256 MB"), 256);
    renderCacheCombo->addItem(QStringLiteral("512 MB"), 512);
    renderCacheCombo->addItem(QStringLiteral("1024 MB"), 1024);
    renderCacheCombo->addItem(QStringLiteral("2048 MB"), 2048);
    const int rcIdx = renderCacheCombo->findData(settings_.renderCacheMb());
    renderCacheCombo->setCurrentIndex(rcIdx >= 0 ? rcIdx : 0);
    perfForm->addRow(trKo("렌더 메모리 캐시"), renderCacheCombo);

    auto* diskCacheCombo = new QComboBox(perfGroup);
    diskCacheCombo->addItem(trKo("사용 안 함"), 0);
    diskCacheCombo->addItem(QStringLiteral("50 MB"), 50);
    diskCacheCombo->addItem(QStringLiteral("100 MB"), 100);
    diskCacheCombo->addItem(QStringLiteral("250 MB"), 250);
    diskCacheCombo->addItem(QStringLiteral("256 MB"), 256);
    diskCacheCombo->addItem(QStringLiteral("500 MB"), 500);
    diskCacheCombo->addItem(QStringLiteral("512 MB"), 512);
    diskCacheCombo->addItem(trKo("1024 MB (기본값)"), 1024);
    diskCacheCombo->addItem(QStringLiteral("2048 MB"), 2048);
    const int dcIdx = diskCacheCombo->findData(settings_.diskCacheMb());
    diskCacheCombo->setCurrentIndex(dcIdx >= 0 ? dcIdx : 7);
    perfForm->addRow(trKo("디스크 캐시"), diskCacheCombo);

    auto* cacheRow = new QWidget(perfGroup);
    auto* cacheRowLayout = new QHBoxLayout(cacheRow);
    cacheRowLayout->setContentsMargins(0, 0, 0, 0);
    cacheRowLayout->setSpacing(8);
    auto* cacheSizeLabel = new QLabel(
        trKo("디스크 사용 중: %1").arg(formatCacheBytes(computeDiskCacheBytes())), cacheRow);
    cacheSizeLabel->setProperty("role", QStringLiteral("secondary"));
    auto* clearCacheBtn = new QPushButton(trKo("캐시 비우기"), cacheRow);
    clearCacheBtn->setObjectName(QStringLiteral("clearCacheButton"));
    clearCacheBtn->setAutoDefault(false);
    cacheRowLayout->addWidget(cacheSizeLabel, 1);
    cacheRowLayout->addWidget(clearCacheBtn);
    connect(clearCacheBtn, &QPushButton::clicked, &dlg, [&]() {
        if (QMessageBox::question(
                &dlg,
                trKo("캐시 비우기"),
                trKo("디스크 장면 캐시, 홈 미리보기 캐시 및 메모리 렌더 캐시를 비울까요?\n(문서 파일과 설정·즐겨찾기·주석은 유지됩니다.)"),
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::No) != QMessageBox::Yes) {
            return;
        }
        const qint64 freed = clearAllCaches();
        const qint64 remaining = computeDiskCacheBytes();
        cacheSizeLabel->setText(trKo("디스크 사용 중: %1").arg(formatCacheBytes(remaining)));
        if (remaining > 0 && freed == 0) {
            QMessageBox::information(
                &dlg,
                trKo("캐시 비우기"),
                trKo("메모리 캐시를 비웠습니다. 일부 디스크 캐시 파일은 다른 창에서 사용 중이어서 건너뛰었습니다."));
        } else {
            const QString msg = trKo("캐시를 비웠습니다 (%1 확보).").arg(formatCacheBytes(freed));
            statusBar()->showMessage(msg, 4000);
            QMessageBox::information(&dlg, trKo("캐시 비우기"), msg);
        }
    });
    perfForm->addRow(trKo("캐시 관리"), cacheRow);
    bodyLayout->addWidget(perfGroup);

    // 3. 시작 및 언어
    auto* startupGroup = new QGroupBox(trKo("시작 및 언어"), body);
    auto* startupForm = new QFormLayout(startupGroup);
    startupForm->setSpacing(10);

    auto* workspaceCombo = new QComboBox(startupGroup);
    workspaceCombo->addItem(trKo("리더 모드 (문서 열람)"), QStringLiteral("reader"));
    workspaceCombo->addItem(trKo("편집기 모드 (PDF 편집)"), QStringLiteral("editor"));
    const int wsIdx = workspaceCombo->findData(settings_.startupWorkspace());
    workspaceCombo->setCurrentIndex(wsIdx >= 0 ? wsIdx : 0);
    startupForm->addRow(trKo("기본 시작 작업 공간"), workspaceCombo);

    auto* sessionRestoreCombo = new QComboBox(startupGroup);
    sessionRestoreCombo->setObjectName(QStringLiteral("sessionRestoreCombo"));
    sessionRestoreCombo->addItem(trKo("항상 물어보기 (권장)"), QStringLiteral("ask"));
    sessionRestoreCombo->addItem(trKo("이전 탭 자동 복원"), QStringLiteral("auto"));
    sessionRestoreCombo->addItem(trKo("복원 안 함 (비정상 종료 시에만 묻기)"), QStringLiteral("off"));
    const int srIdx = sessionRestoreCombo->findData(settings_.sessionRestoreMode());
    sessionRestoreCombo->setCurrentIndex(srIdx >= 0 ? srIdx : 0);
    startupForm->addRow(trKo("시작 시 이전 탭 복원"), sessionRestoreCombo);

    auto* langCombo = new QComboBox(startupGroup);
    langCombo->addItem(trKo("한국어"), QStringLiteral("ko"));
    langCombo->addItem(QStringLiteral("English"), QStringLiteral("en"));
    const int langIdx = langCombo->findData(settings_.uiLanguage());
    langCombo->setCurrentIndex(langIdx >= 0 ? langIdx : 0);
    startupForm->addRow(trKo("언어 (편집기/재시작 후 반영)"), langCombo);
    bodyLayout->addWidget(startupGroup);

    // 4. 업데이트
    auto* updateGroup = new QGroupBox(trKo("업데이트 및 시스템"), body);
    auto* updateForm = new QFormLayout(updateGroup);
    updateForm->setSpacing(10);
    auto* silentCheck = new QCheckBox(trKo("업데이트 설치 시 추가 확인 없이 진행"), updateGroup);
    silentCheck->setChecked(settings_.silentInstallEnabled());
    updateForm->addRow(trKo("자동 업데이트"), silentCheck);
    auto* sidecarCheck = new QCheckBox(
        trKo("원본 PDF를 수정하지 않고 별도 사이드카 파일에 주석 자동 저장"), updateGroup);
    sidecarCheck->setChecked(settings_.annotationSidecarAutosave());
    updateForm->addRow(trKo("주석 보관"), sidecarCheck);
    auto* defaultAppBtn = new QPushButton(trKo("PDF 기본 앱 / 브라우저 설정..."), updateGroup);
    connect(defaultAppBtn, &QPushButton::clicked, this, &MainWindow::showDefaultAppDialog);
    updateForm->addRow(trKo("기본 앱"), defaultAppBtn);
    bodyLayout->addWidget(updateGroup);
    updateGroup->setVisible(!embeddedMode_);

    bodyLayout->addStretch(1);
    scroll->setWidget(body);
    outer->addWidget(scroll, 1);

    auto* btnRow = new QHBoxLayout();
    auto* resetBtn = new QPushButton(trKo("기본값 복원"), &dlg);
    connect(resetBtn, &QPushButton::clicked, &dlg, [&]() {
        themeCombo->setCurrentIndex(0);
        scrollCombo->setCurrentIndex(0);
        sidebarCombo->setCurrentIndex(0);
        badgeCombo->setCurrentIndex(0);
        backendCombo->setCurrentIndex(0);
        diagCheck->setChecked(false);
        renderCacheCombo->setCurrentIndex(0);
        diskCacheCombo->setCurrentIndex(std::max(0, diskCacheCombo->findData(1024)));
        workspaceCombo->setCurrentIndex(0);
        sessionRestoreCombo->setCurrentIndex(0);
        silentCheck->setChecked(false);
        sidecarCheck->setChecked(false);
        editedCalibrations.clear();
        loadSelectedMonitorUi();
    });

    auto* okBtn = new QPushButton(trKo("확인"), &dlg);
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
        settings_.setSessionRestoreMode(sessionRestoreCombo->currentData().toString());
        settings_.setUiLanguage(langCombo->currentData().toString());
        settings_.setAnnotationSidecarAutosave(sidecarCheck->isChecked());
        settings_.setDisplayCalibrations(editedCalibrations);
        if (!embeddedMode_) settings_.setSilentInstallEnabled(silentCheck->isChecked());
    }
    applyDisplayCalibrationSetting(editedCalibrations);
    applyRenderCacheSetting(renderCacheCombo->currentData().toInt());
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
    statusBar()->showMessage(trKo("환경설정을 저장했습니다."), 3000);
}


void MainWindow::showHelpDialog() {
    const bool korean = (resolveEffectiveUpdateLanguage(settings_) == QLatin1String("ko"));
    QDialog dlg(this);
    dlg.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    dlg.setWindowTitle(korean ? trKo("Leaflet 사용법") : QStringLiteral("Leaflet User Guide"));
    dlg.resize(680, 620);
    auto* layout = new QVBoxLayout(&dlg);
    auto* browser = new QTextBrowser(&dlg);
    browser->setOpenExternalLinks(true);
    // i18n-bilingual-block:start
    if (korean) {
        browser->setHtml(QStringLiteral(
            "<h2>Leaflet v%1 사용법</h2>"
            "<p style='color:#666'>가벼운 PDF·EPUB·AI·EPS·HWP/HWPX 보기 · 양식 입력 · 서명 · 주석 · OCR · 편집 도구</p>"
            "<h3>파일 · 탭 · 업데이트</h3>"
            "<ul>"
            "<li><b>Ctrl+O / Ctrl+T / Ctrl+W</b>: 열기(다중 선택) / 새 탭 / 탭 닫기</li>"
            "<li><b>EPUB</b>: 글꼴 크기·여백·테마·자동 리플로우·목차·검색·북마크·PDF로 저장</li>"
            "<li><b>Ctrl+Shift+T / Ctrl+Shift+N</b>: 닫은 탭 다시 열기 / 새 창 (탭 드래그로 분리)</li>"
            "<li><b>Ctrl+S</b>: 리더의 미저장 주석 또는 편집기 변경 사항을 안전하게 저장</li>"
            "<li><b>Ctrl+P</b>: 통합 인쇄 미리보기 (프린터·범위·방향·역순·매수·양면·오버프린트 확인)</li>"
            "<li><b>Ctrl+E</b>: PDF 편집 창 열기 / HWPX 본문·표 셀·메모 직접 편집</li>"
            "<li>GitHub판은 24시간마다 업데이트를 확인하며(종량제·테더링 제외), SHA-256 검증 후 설치합니다.</li>"
            "</ul>"
            "<h3>보기 · 이동 · 검색</h3>"
            "<ul>"
            "<li><b>Ctrl+= / Ctrl+- / Ctrl+휠</b>: 확대·축소 &nbsp;|&nbsp; <b>Alt+= / Alt+- / Alt+휠</b>: 1% 미세 조절</li>"
            "<li><b>Ctrl+0 / Ctrl+9 / Ctrl+1</b>: 폭 맞춤 / 쪽 맞춤 / 100% (최대 3200%)</li>"
            "<li><b>Ctrl+Shift+2</b>: 두 장 보기 &nbsp;|&nbsp; <b>Ctrl+[ / Ctrl+]</b>: 보기 회전</li>"
            "<li><b>Ctrl+G</b>: 페이지 이동 &nbsp;|&nbsp; <b>Alt+← / Alt+→</b> (마우스 뒤로/앞으로): 보기 기록</li>"
            "<li><b>Ctrl+F / F3 / Shift+F3</b>: 문서 찾기 &nbsp;|&nbsp; <b>Ctrl+Shift+C</b>: 읽기 순서 복사</li>"
            "<li><b>Ctrl+Shift+B</b>: 왼쪽 패널 전환 &nbsp;|&nbsp; <b>F5 / F11</b>: 프레젠테이션 / 전체화면</li>"
            "</ul>"
            "<h3>양식(AcroForm) · 서명/도장 · 주석</h3>"
            "<ul>"
            "<li><b>양식 입력</b>: 입력 가능한 PDF 양식 필드를 클릭해 바로 입력(한글·여러 줄·체크박스·라디오·드롭다운·목록)하고 저장</li>"
            "<li><b>Ctrl+Alt+S</b>: 서명/도장 삽입 (펜 그리기, 이미지 배경 자동 투명화, 보관함, 실시간 미리보기 배치)</li>"
            "<li><b>Ctrl+Shift+S</b>: 다른 이름으로 저장 (저장 옵션 포함)</li>"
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
            "<p style='color:#666'>Lightweight PDF, EPUB, AI, EPS, HWP/HWPX reader, forms, signatures, annotations, OCR, and editor</p>"
            "<h3>Files, Tabs, and Updates</h3>"
            "<ul>"
            "<li><b>Ctrl+O / Ctrl+T / Ctrl+W</b>: Open (multi-select) / New tab / Close tab</li>"
            "<li><b>EPUB</b>: Reflow reading with font size, margins, themes, TOC, search, bookmarks, and Save as PDF</li>"
            "<li><b>Ctrl+Shift+T / Ctrl+Shift+N</b>: Reopen closed tab / New window (drag tab to detach)</li>"
            "<li><b>Ctrl+S</b>: Safely save unsaved reader annotations or editor changes</li>"
            "<li><b>Ctrl+P</b>: Integrated print preview with range, duplex, orientation, and overprint check</li>"
            "<li><b>Ctrl+E</b>: Open PDF Editor / edit HWPX body, table-cell text, and memos</li>"
            "<li>GitHub builds verify updates with SHA-256 and skip auto-checks on metered connections.</li>"
            "</ul>"
            "<h3>View, Navigation, and Search</h3>"
            "<ul>"
            "<li><b>Ctrl+= / Ctrl+- / Ctrl+Wheel</b>: Zoom &nbsp;|&nbsp; <b>Alt+= / Alt+- / Alt+Wheel</b>: 1% step</li>"
            "<li><b>Ctrl+0 / Ctrl+9 / Ctrl+1</b>: Fit width / Fit page / 100% (up to 3200%)</li>"
            "<li><b>Ctrl+Shift+2</b>: Two-page view &nbsp;|&nbsp; <b>Ctrl+[ / Ctrl+]</b>: Rotate view</li>"
            "<li><b>Ctrl+G</b>: Go to page &nbsp;|&nbsp; <b>Alt+Left / Alt+Right</b>: History navigation</li>"
            "<li><b>Ctrl+F / F3 / Shift+F3</b>: Find &nbsp;|&nbsp; <b>Ctrl+Shift+C</b>: Copy in reading order</li>"
            "<li><b>Ctrl+Shift+B</b>: Cycle sidebar &nbsp;|&nbsp; <b>F5 / F11</b>: Presentation / Full screen</li>"
            "</ul>"
            "<h3>Forms (AcroForm), Signatures, and Annotations</h3>"
            "<ul>"
            "<li>Click form fields directly to fill Korean/multiline text, checkboxes, radios, combo and list boxes.</li>"
            "<li><b>Ctrl+Alt+S</b>: Insert signature/stamp (pen pad, white-bg removal, saved library, live preview)</li>"
            "<li><b>Ctrl+Shift+S</b>: Save As (with Save Options)</li>"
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
    // i18n-bilingual-block:end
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
            view->setPlainText(content.isEmpty() ? trKo("(라이선스 파일을 찾을 수 없습니다.)") : content);
        }
        tabs->addTab(view, title);
    };
    const QString summaryHtml = trKo(
        "<h3>Leaflet v%1</h3>"
        "<p>Copyright (c) 2026 loselessss and contributors · MIT License</p>"
        "<p>제작자 문의: <a href='mailto:loseless@naver.com'>loseless@naver.com</a></p>"
        "<p>이 소프트웨어는 PDF 문서 처리 및 렌더링을 위해 오픈소스 라이브러리를 사용합니다. "
        "해당 버전의 소스 코드 및 의존성 안내는 아래에서 확인할 수 있습니다.</p>"
        "<p><a href='%2'>%2</a></p>"
    ).arg(QStringLiteral(LEAFLET_APP_VERSION), sourceUrl);
    addTextTab(trKo("요약"), summaryHtml, true);
    addTextTab(QStringLiteral("MIT (Leaflet)"), readTextAsset(QStringLiteral("LICENSE")));
    addTextTab(trKo("라이선스 목록"), readTextAssetFirst({"LICENSES.md", "licenses/LICENSES.md"}));
    addTextTab(QStringLiteral("AGPL-3.0"), readTextAsset(QStringLiteral("licenses/AGPL-3.0.txt")));
    addTextTab(QStringLiteral("GPL-3.0"), readTextAsset(QStringLiteral("licenses/GPL-3.0.txt")));
    addTextTab(QStringLiteral("LGPL-3.0"), readTextAsset(QStringLiteral("licenses/LGPL-3.0.txt")));
    addTextTab(QStringLiteral("Apache-2.0"), readTextAsset(QStringLiteral("licenses/Apache-2.0.txt")));
    addTextTab(trKo("소스 안내"), readTextAssetFirst({"SOURCE_CODE.md", "docs/development/SOURCE_CODE.md"}));
    layout->addWidget(tabs, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dlg);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::accept);
    layout->addWidget(buttons);
    applyWindowDarkTitleBar(&dlg, darkTheme_);
    dlg.exec();
}

void MainWindow::showDefaultAppDialog() {
    QDialog dlg(this);
    dlg.setWindowTitle(trKo("PDF 기본 앱 / 브라우저 설정"));
    dlg.resize(480, 290);
    auto* layout = new QVBoxLayout(&dlg);
    auto* desc = new QLabel(
        trKo("Windows 기본 앱에서 PDF 연결 프로그램을 선택하거나, 브라우저에서 PDF를 외부 앱(Leaflet)으로 열도록 사용자별 정책(HKCU)을 전환합니다."),
        &dlg);
    desc->setWordWrap(true);
    layout->addWidget(desc);

    auto* winBtn = new QPushButton(trKo("Windows 기본 앱 설정 열기"), &dlg);
    winBtn->setProperty("accent", true);
    connect(winBtn, &QPushButton::clicked, &dlg, []() {
        QDesktopServices::openUrl(QUrl(QStringLiteral("ms-settings:defaultapps")));
    });
    layout->addWidget(winBtn);

    auto* edgeCheck = new QCheckBox(trKo("Microsoft Edge에서 PDF를 항상 외부 앱으로 열기"), &dlg);
    auto* chromeCheck = new QCheckBox(trKo("Google Chrome에서 PDF를 항상 외부 앱으로 열기"), &dlg);
    auto* firefoxCheck = new QCheckBox(trKo("Mozilla Firefox에서 내장 PDF 뷰어 끄기"), &dlg);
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
    auto* note = new QLabel(trKo("※ 브라우저 정책 변경은 브라우저를 다시 시작하면 반영됩니다."), &dlg);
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
        statusBar()->showMessage(trKo("브라우저 PDF 설정을 저장했습니다."), 3000);
    }
}

