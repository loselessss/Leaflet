#pragma once

#include "dx12_canvas.h"
#include "reader_tab.h"
#include "form_popup.h"
#include "pdf_bridge.h"
#include "settings_store.h"
#include "signature_dialog.h"
#include "updater.h"

#include <QByteArray>
#include <QImage>
#include <QMainWindow>
#include <QPointer>
#include <QProcess>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QCloseEvent>
#include <QLocalServer>
#include <QNetworkAccessManager>
#include <QPoint>
#include <QTimer>
#include <QVector>
#include <atomic>
#include <memory>

class DocumentTabs;
class EditorWindow;
class HomePage;
class QAction;
class QActionGroup;
class QFileSystemWatcher;
class QFrame;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QMenu;
class QMenuBar;
class QPushButton;
class QScrollBar;
class QShortcut;
class QSlider;
class QSpinBox;
class QSplitter;
class QStackedWidget;
class QTabBar;
class QToolBar;
class QToolButton;
class QTreeWidget;
class SceneService;
class ThumbnailList;
class WindowChrome;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(bool smokeMode = false, QWidget* parent = nullptr);
    ~MainWindow() override;

    bool openDocument(const QString& path, const ReadingPosition* overrideView = nullptr);
    void startSingleInstanceServer(const QString& serverName);
    void restoreStartupSession(const QStringList& initialPdfs, bool restoreSessionTabs);
    void restoreStartupSession(const QString& initialPdf, bool restoreSessionTabs) {
        restoreStartupSession(initialPdf.isEmpty() ? QStringList{} : QStringList{initialPdf}, restoreSessionTabs);
    }
    void scheduleAutoUpdateCheck();
    qint64 profileVideoUsage() const {
        return currentTab() ? currentTab()->canvas()->videoUsage() : -1;
    }
    QString effectiveColor() const {
        return currentTab() && currentTab()->canvas()->isCmyk() ? "cmyk" : "rgb";
    }
    Dx12Canvas* activeCanvas() const {
        return currentTab() ? currentTab()->canvas() : nullptr;
    }
    bool isPowerSaver() const { return powerSaver_; }
    bool isReadOnly() const { return readOnlyMode_; }
    bool isUpdaterEnabled() const { return !embeddedMode_ && !isMsixPackagedHint(); }
    bool isEditorBlocked() const { return readOnlyMode_ || embeddedMode_; }
    void launchEditor(const QString& path) { openEditor(path); }
    QJsonObject runParitySmoke(const QString& pdfPath, const QString& scanPdfPath, const QString& uiLang);
    QJsonObject runSelfTest(const QString& suite, const QStringList& extraPaths);

signals:
    void smokeFrameReady(
        int pages, const QString& backend, const QString& adapter, bool isDx12,
        bool gpuScene, const QString& fallbackReason);

protected:
    void showEvent(QShowEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void changeEvent(QEvent* event) override;
    bool nativeEvent(const QByteArray& eventType, void* message, qintptr* result) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private slots:
    void onOpenDialog();
    void onCloseTab(int index, bool recordClosed = true);
    void onCurrentTabChanged(int index);
    void onTabBarContextMenu(const QPoint& pos);
    void syncToolbar();
    void setReaderActionsForEditorMode(bool inEditor);

private:
    ReaderTab* currentTab() const;
    void setupUi();
    void buildMenus();
    void rebuildRecentMenu();
    void rebuildFavMenu();
    void applyAppearanceChoice(const QString& choice);
    void syncAppearanceActions();
    void selectRenderBackend(const QString& mode);
    void applyRenderCacheSetting(int mb);
    void applyDisplayCalibrationSetting(const QHash<QString, DisplayCalibration>& map);
    void selectTabBadgeMode(const QString& mode);
    void selectPageScrollMode(const QString& mode);
    void selectSidebarMode(const QString& mode, bool persist = true);
    void cycleSidebarMode();
    void toggleFullScreenMode();
    void togglePresentationMode();
    void revealInExplorer(const QString& path);
    void printCurrentDocument();
    void shareCurrentDocument();
    void openEditor(const QString& pdfPath = QString());
    void closeTabEditor(ReaderTab* tab);
    void showPreferencesDialog();
    void showDefaultAppDialog();
    void showHelpDialog();
    void showLicensesDialog();
    void checkForUpdates(bool silent);
    void presentUpdateDialog(const AvailableUpdate& update);
    bool confirmUnsavedBeforeClosing();
    void applySceneDiskCacheSetting();
    qint64 computeDiskCacheBytes() const;
    qint64 clearAllCaches();
    void scheduleSessionSave();
    SessionState captureSessionState() const;
    void persistSessionAndPositions();
    void applyRestoredSession(const SessionState& state, bool switchToRestored);
    void showSessionRestoreBanner(const SessionState& state, bool fromCrash);
    void dismissSessionRestoreBanner(bool persistCurrent);
    void detachTabToNewWindow(int index);
    void updateRenderDiagnostics(ReaderTab* tab, bool onDoc, bool hasDoc);
    void refreshPowerMode(bool force = false);
    void applyRibbonVisibility();
    void syncAnnotRibbonBar();
    void applyAnnotStyleChange(const QColor& color, double widthPt, double opacity, bool changeColor, bool changeWidth, bool changeOpacity);
    void showHome();
    void showTabs();

    SettingsStore settings_;
    static bool isMsixPackagedHint();
    bool smokeMode_ = false;
    bool embeddedMode_ = false;
    bool readOnlyMode_ = false;
    bool darkTheme_ = false;
    bool cpuDefault_ = false;
    bool powerSaver_ = false;
    bool onBattery_ = false;
    bool powerEnergySaver_ = false;
    bool powerEfficiencyOverlay_ = false;
    void* powerNotifyAcDc_ = nullptr;
    void* powerNotifySaver_ = nullptr;
    QTimer powerPollTimer_;
    bool commandBarUserHidden_ = false;
    bool presentationActive_ = false;
    bool presentationPrevFullscreen_ = false;
    bool presentationPrevMaximized_ = false;
    QRect presentationPrevNormalGeometry_;
    bool fullScreenPrevMaximized_ = false;
    QRect fullScreenPrevNormalGeometry_;
    int presentationPrevPage_ = 0;
    double presentationPrevZoom_ = 1.0;
    double presentationPrevScrollX_ = 0.0;
    double presentationPrevScrollY_ = 0.0;
    QString presentationPrevSidebar_ = QStringLiteral("thumbnails");
    QVector<SessionTabState> closedTabs_;
    QVector<QPointer<EditorWindow>> editorWindows_;
    bool tabDragActive_ = false;
    int tabDragIndex_ = -1;
    QPointer<ReaderTab> tabDragWidget_;
    QPoint tabDragStartPos_;
    QTimer sessionSaveTimer_;
    QLocalServer* singleInstanceServer_ = nullptr;
    QNetworkAccessManager* network_ = nullptr;
    BackgroundUpdater* backgroundUpdater_ = nullptr;
    bool updateCheckInFlight_ = false;
    bool updateHandoffInProgress_ = false;

    SceneService* sceneService_ = nullptr;
    QTabBar* captionTabBar_ = nullptr;
    WindowChrome* chrome_ = nullptr;
    QMenuBar* menuBar_ = nullptr;
    QMenu* recentMenu_ = nullptr;
    QMenu* favMenu_ = nullptr;
    QMenu* appearanceMenu_ = nullptr;
    QMenu* sidebarMenu_ = nullptr;
    QMenu* ribbonMenu_ = nullptr;
    QToolBar* commandBar_ = nullptr;
    QToolBar* annotRibbonBar_ = nullptr;
    QToolButton* themeRibbonBtn_ = nullptr;
    QToolButton* annotRibbonBtn_ = nullptr;
    QToolButton* sidebarRibbonBtn_ = nullptr;
    bool annotRibbonUserExpanded_ = false;
    bool annotRibbonAutoExpanded_ = false;
    QString annotActiveStyleKind_ = QStringLiteral("line");
    QLabel* annotStyleBadge_ = nullptr;
    QToolButton* annotRectBarBtn_ = nullptr;
    QToolButton* annotArrowBarBtn_ = nullptr;
    QToolButton* annotInkBarBtn_ = nullptr;
    QVector<QToolButton*> annotColorBtns_;
    QStringList annotPresetColors_;
    QToolButton* annotCustomColorBtn_ = nullptr;
    QAction* annotWidthSep_ = nullptr;
    QAction* annotWidthAction_ = nullptr;
    QSlider* annotWidthSlider_ = nullptr;
    QLabel* annotWidthValueLabel_ = nullptr;
    QSlider* annotOpacitySlider_ = nullptr;
    QLabel* annotOpacityValueLabel_ = nullptr;
    int annotWidthCommitted_ = 4;    // half-pt units (4 == 2.0pt)
    int annotOpacityCommitted_ = 100; // percent (10..100)
    QToolButton* annotSelNoteBtn_ = nullptr;
    QToolButton* annotSelDeleteBtn_ = nullptr;
    QToolButton* annotCollapseBtn_ = nullptr;
    struct RibbonSlot {
        QString id;
        QString label;
        QAction* toolbarAction = nullptr;
        QAction* sourceAction = nullptr;
        QString iconName;
        bool isSeparator = false;
    };
    QVector<RibbonSlot> ribbonSlots_;
    QSet<QString> hiddenRibbonItems_;
    QHash<QString, QAction*> ribbonToggleActs_;
    QFrame* sessionRestoreBanner_ = nullptr;
    QLabel* sessionRestoreLabel_ = nullptr;
    QPushButton* sessionRestoreAcceptBtn_ = nullptr;
    QToolButton* sessionRestoreDismissBtn_ = nullptr;
    SessionState pendingRestoreSession_;
    bool initializingSession_ = false;
    QStackedWidget* stack_ = nullptr;
    HomePage* homePage_ = nullptr;
    DocumentTabs* tabs_ = nullptr;

    QAction* reopenTabAct_ = nullptr;
    QAction* openAct_ = nullptr;
    QAction* newWindowAct_ = nullptr;
    QAction* printAct_ = nullptr;
    QAction* shareAct_ = nullptr;
    QAction* openEditorAct_ = nullptr;
    QAction* homeAct_ = nullptr;
    QAction* openLocationAct_ = nullptr;
    QAction* preferencesAct_ = nullptr;
    QAction* closeTabAct_ = nullptr;
    QAction* quitAct_ = nullptr;

    QAction* copyAct_ = nullptr;
    QAction* copyReadingOrderAct_ = nullptr;
    QAction* selectAllAct_ = nullptr;
    QAction* highlightAct_ = nullptr;
    QAction* highlightNoteAct_ = nullptr;
    QAction* underlineAct_ = nullptr;
    QAction* strikeoutAct_ = nullptr;
    QAction* annotRectAct_ = nullptr;
    QAction* annotArrowAct_ = nullptr;
    QAction* annotInkAct_ = nullptr;
    QAction* exportAnnotsAct_ = nullptr;
    QAction* noteAct_ = nullptr;
    QAction* annotUndoAct_ = nullptr;
    QAction* annotRedoAct_ = nullptr;
    QAction* annotSaveAct_ = nullptr;
    QAction* annotSaveAsAct_ = nullptr;
    QAction* exportAct_ = nullptr;
    QAction* signStampAct_ = nullptr;
    QAction* formHighlightAct_ = nullptr;
    QAction* annotManagerAct_ = nullptr;
    QAction* addBookmarkAct_ = nullptr;
    QAction* searchAct_ = nullptr;
    QAction* findNextAct_ = nullptr;
    QAction* findPrevAct_ = nullptr;

    QActionGroup* themeGroup_ = nullptr;
    QAction* themeSystemAct_ = nullptr;
    QAction* themeLightAct_ = nullptr;
    QAction* themeDarkDocAct_ = nullptr;
    QAction* themeDarkUiAct_ = nullptr;

    QActionGroup* rendererGroup_ = nullptr;
    QAction* renderAutoAct_ = nullptr;
    QAction* renderGpuAct_ = nullptr;
    QAction* renderCpuAct_ = nullptr;
    QAction* renderDiagAct_ = nullptr;
    QAction* copyDiagAct_ = nullptr;

    QActionGroup* renderCacheGroup_ = nullptr;
    QHash<int, QAction*> renderCacheActs_;
    QActionGroup* diskCacheGroup_ = nullptr;
    QHash<int, QAction*> diskCacheActs_;

    QAction* pageOrganizerAct_ = nullptr;
    QAction* fullOcrAct_ = nullptr;
    QAction* compressPdfAct_ = nullptr;
    QAction* imagesToPdfAct_ = nullptr;
    QAction* visualDiffAct_ = nullptr;
    QAction* sanitizeAct_ = nullptr;

    QActionGroup* tabBadgeGroup_ = nullptr;
    QAction* badgeColorDeviceAct_ = nullptr;
    QAction* badgeColorAct_ = nullptr;
    QAction* badgeDeviceAct_ = nullptr;
    QAction* badgeModeDeviceAct_ = nullptr;
    QAction* badgeNoneAct_ = nullptr;

    QActionGroup* scrollModeGroup_ = nullptr;
    QAction* scrollContinuousAct_ = nullptr;
    QAction* scrollSingleAct_ = nullptr;
    QAction* scrollModeRibbonAct_ = nullptr;

    QAction* rotateCcwAct_ = nullptr;
    QAction* rotateCwAct_ = nullptr;
    QAction* backViewAct_ = nullptr;
    QAction* forwardViewAct_ = nullptr;

    QAction* zoomInAct_ = nullptr;
    QAction* zoomOutAct_ = nullptr;
    QAction* zoomInFineAct_ = nullptr;
    QAction* zoomOutFineAct_ = nullptr;
    QAction* fitWidthAct_ = nullptr;
    QAction* fitPageAct_ = nullptr;
    QAction* actualSizeAct_ = nullptr;
    QAction* twoPageAct_ = nullptr;

    QActionGroup* sidebarGroup_ = nullptr;
    QAction* sidebarNoneAct_ = nullptr;
    QAction* sidebarThumbAct_ = nullptr;
    QAction* sidebarPagesAct_ = nullptr;
    QAction* sidebarBookmarkAct_ = nullptr;
    QAction* sidebarSearchAct_ = nullptr;
    QAction* sidebarAnnotAct_ = nullptr;
    QAction* sidebarCycleAct_ = nullptr;
    QAction* commandBarToggleAct_ = nullptr;
    QAction* rulersAct_ = nullptr;
    QAction* gridAct_ = nullptr;
    QActionGroup* splitGroup_ = nullptr;
    QAction* splitNoneAct_ = nullptr;
    QAction* splitHorizAct_ = nullptr;
    QAction* splitVertAct_ = nullptr;

    QAction* presentationAct_ = nullptr;
    QAction* fullAct_ = nullptr;
    QAction* gotoPageAct_ = nullptr;
    QAction* nextAct_ = nullptr;
    QAction* prevAct_ = nullptr;

    QActionGroup* toolGroup_ = nullptr;
    QAction* selectToolAct_ = nullptr;
    QAction* handAct_ = nullptr;
    QAction* favAct_ = nullptr;

    QAction* helpAct_ = nullptr;
    QAction* licenseAct_ = nullptr;
    QAction* checkUpdateAct_ = nullptr;
    QAction* aboutAct_ = nullptr;

    QShortcut* escShortcut_ = nullptr;

    QLabel* renderDiagLabel_ = nullptr;
    QWidget* pageJumpBox_ = nullptr;
    QLineEdit* pageJumpEdit_ = nullptr;
    QIntValidator* pageJumpValidator_ = nullptr;
    QLabel* pageTotalLabel_ = nullptr;
    QWidget* zoomBox_ = nullptr;
    QToolButton* zoomStepOutBtn_ = nullptr;
    QSpinBox* zoomSpin_ = nullptr;
    QToolButton* zoomStepInBtn_ = nullptr;
};
