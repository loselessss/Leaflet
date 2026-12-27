#pragma once

#include "dx12_canvas.h"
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

class ReaderTab : public QWidget {
    Q_OBJECT
public:
    explicit ReaderTab(
        SceneService* service, int sidebarWidth, bool cpuDefault, bool darkTheme, bool docNight,
        QWidget* parent = nullptr);
    ~ReaderTab() override;

    bool openPath(const QString& path, QString* errorOut = nullptr);
    void setInitialPage0Preview(const QImage& preview) { seededPage0Thumb_ = preview; }
    ReadingPosition captureViewState() const;
    void applyViewState(const ReadingPosition& pos);
    Dx12Canvas* canvas() const { return canvas_; }
    QString displayPath() const { return displayPath_; }
    QString renderPdfPath() const { return renderPdfPath_; }
    bool isHwpx() const { return isHwpx_; }
    QString hancomLabel() const { return hancomLabel_; }
    bool isPreparing() const { return preparing_; }
    QString tabTitle(const QString& badgeMode = QStringLiteral("color_device")) const;

    void setSidebarVisible(bool visible);
    bool isSidebarVisible() const;
    QString sidebarMode() const { return sidebarMode_; }
    void setSidebarMode(const QString& mode);
    void setPresentationChromeHidden(bool hidden);
    void applyTheme(bool dark, bool docNight);

    void goToPageWithHistory(int pageIndex);
    void navigateHistory(bool back);
    bool canNavigateBack() const { return navHistoryIdx_ > 0; }
    bool canNavigateForward() const { return navHistoryIdx_ + 1 < navHistory_.size(); }

    void openSearch();
    void closeSearch();
    bool isSearchOpen() const { return sidebarMode_ == QStringLiteral("search"); }
    void nextSearchHit();
    void prevSearchHit();

    void applyThumbnail(int gen, int page, const QImage& image);
    void applyOutline(int gen, const QVector<PdfOutlineItem>& items);
    void applyFormWidgets(int gen, const QVector<PdfFormWidget>& widgets, bool editable);
    void applySearchResults(int gen, const QVector<Dx12Canvas::SearchHit>& hits, bool likelyScanned = false);
    bool applyInPlaceEdit(const QJsonArray& ops, const QString& successStatus, bool reloadDocument = true);
    void highlightSelection();
    void startNotePlacement();
    void startSignaturePlacement();
    void setFormHighlightEnabled(bool enabled);
    bool isFormHighlightEnabled() const;
    void setEmbeddedInEditor(bool embedded) { embeddedInEditor_ = embedded; }
    void openAnnotationManager();
    void setAnnotationSidecarMode(bool enabled) { annotSidecarMode_ = enabled; }
    bool annotationSidecarMode() const { return annotSidecarMode_; }
    QString annotationSidecarPath() const;
    static QString sha256FileHex(const QString& path);
    bool saveAnnotationSidecar(QString* errorOut = nullptr);
    bool tryLoadAnnotationSidecar();
    bool discardReaderAnnotations();
    int annotationHistoryCount() const { return static_cast<int>(annotHistory_.size()); }
    bool applyReaderAnnotationOp(const QJsonObject& op, const QString& successStatus);
    bool undoReaderAnnotation();
    bool redoReaderAnnotation();
    bool canUndoReaderAnnotation() const { return annotCursor_ > 0; }
    bool canRedoReaderAnnotation() const { return annotCursor_ < annotHistory_.size(); }
    bool hasUnsavedAnnotations() const { return annotCursor_ != annotSavedCursor_; }
    bool saveReaderAnnotations();
    bool saveReaderAnnotationsAs();
    void addBookmarkAtCurrentPage();
    void importBookmarksFromTxt();
    void exportHancomPdf();
    void reloadFromDiskPreservingView();
    bool reloadEditedPdf(const QString& pdfPath, int editedPage = -1, QString* errorOut = nullptr);
    void runSearchForSmoke(const QString& query);
    void setSearchThumbnailFilter(bool enabled);
    void syncSearchHitRotation();
    bool isSearchOcrOfferVisible() const;
    int searchHitCount() const { return searchHits_.size(); }
    int visibleThumbnailCount() const;

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

signals:
    void tabUpdated();
    void openFailed(const QString& message);
    void sidebarModeChanged(const QString& mode);
    void sidebarWidthChanged(int width);
    void requestOcr();

private:
    bool openPdfInternal(const QString& pdfPath, QString* errorOut);
    bool startHwpxConversion(const QString& hwpxPath, QString* errorOut);
    void populateThumbnails();
    void requestVisibleThumbnails();
    void startOutlineLoad();
    void startFormWidgetLoad();
    void updateInfoBanner();
    void runSearch();
    void updateSearchCountLabel();
    void updateSearchThumbnailOverlay();
    void applySearchThumbnailFilter();
    void recordHistory(int pageIndex);
    void onOutlineContextMenu(const QPoint& pos);
    void syncScrollbars(int maxX, int valX, int pageX, int maxY, int valY, int pageY);

    QSplitter* splitter_ = nullptr;
    QFrame* infoBanner_ = nullptr;
    QLabel* infoBannerLabel_ = nullptr;
    QToolButton* infoBannerToggleBtn_ = nullptr;
    QToolButton* infoBannerCloseBtn_ = nullptr;
    QWidget* sidebarContainer_ = nullptr;
    QWidget* sidebarHeader_ = nullptr;
    QToolButton* sidebarTitleBtn_ = nullptr;
    QToolButton* sidebarCloseBtn_ = nullptr;
    QStackedWidget* sidebarStack_ = nullptr;
    ThumbnailList* thumbs_ = nullptr;
    QListWidget* pageList_ = nullptr;
    QTreeWidget* outlineTree_ = nullptr;
    QListWidget* searchResultList_ = nullptr;
    Dx12Canvas* canvas_ = nullptr;
    QScrollBar* vScroll_ = nullptr;
    QScrollBar* hScroll_ = nullptr;

    QWidget* searchBar_ = nullptr;
    QLineEdit* searchEdit_ = nullptr;
    QLabel* searchCountLabel_ = nullptr;
    QToolButton* searchThumbFilterBtn_ = nullptr;
    QToolButton* searchPrevBtn_ = nullptr;
    QToolButton* searchNextBtn_ = nullptr;
    QFrame* searchOcrBanner_ = nullptr;
    QLabel* searchOcrLabel_ = nullptr;
    QPushButton* searchOcrBtn_ = nullptr;
    QTimer searchDebounce_;

    QString displayPath_;
    QString renderPdfPath_;
    QString hancomLabel_;
    QString sidebarMode_ = QStringLiteral("thumbnails");
    QString preSearchSidebarMode_ = QStringLiteral("thumbnails");
    bool presentationHidden_ = false;
    bool embeddedInEditor_ = false;
    bool formBannerDismissed_ = false;
    bool formEditable_ = false;
    int formWidgetCount_ = 0;
    int formGen_ = 0;
    std::shared_ptr<std::atomic<int>> formGenToken_;
    bool hasPendingStamp_ = false;
    SignatureResult pendingStamp_;
    std::unique_ptr<QTemporaryDir> annotTmpDir_;
    QString annotSourceCopy_;
    QString annotWorkingPdf_;
    QJsonArray annotHistory_;
    int annotCursor_ = 0;
    int annotSavedCursor_ = 0;
    int annotRev_ = 0;
    bool annotSidecarMode_ = false;
    bool annotSidecarLoaded_ = false;
    bool isHwpx_ = false;
    bool preparing_ = false;
    std::unique_ptr<QTemporaryDir> hwpxTempDir_;
    QProcess* rhwpProcess_ = nullptr;
    QFileSystemWatcher* hwpxWatcher_ = nullptr;
    QTimer hwpxReloadTimer_;
    ReadingPosition hwpxSavedView_;

    QVector<int> navHistory_;
    int navHistoryIdx_ = -1;
    bool navigatingHistory_ = false;

    int thumbGen_ = 0;
    std::shared_ptr<std::atomic<int>> thumbGenToken_;
    QSet<int> requestedThumbs_;
    QImage seededPage0Thumb_;
    int outlineGen_ = 0;
    int searchGen_ = 0;
    QVector<Dx12Canvas::SearchHit> searchHits_;
    int currentHitIndex_ = -1;
};

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(bool smokeMode = false, QWidget* parent = nullptr);
    ~MainWindow() override;

    bool openDocument(const QString& path, const ReadingPosition* overrideView = nullptr);
    void startSingleInstanceServer(const QString& serverName);
    void restoreStartupSession(const QString& initialPdf, bool restoreSessionTabs);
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
    void onCloseTab(int index);
    void onCurrentTabChanged(int index);
    void onTabBarContextMenu(const QPoint& pos);
    void syncToolbar();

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
    void selectTabBadgeMode(const QString& mode);
    void selectPageScrollMode(const QString& mode);
    void selectSidebarMode(const QString& mode, bool persist = true);
    void cycleSidebarMode();
    void toggleFullScreenMode();
    void togglePresentationMode();
    void revealInExplorer(const QString& path);
    void printCurrentDocument();
    void openEditor(const QString& pdfPath = QString());
    void showPreferencesDialog();
    void showDefaultAppDialog();
    void showHelpDialog();
    void showLicensesDialog();
    void checkForUpdates(bool silent);
    void presentUpdateDialog(const AvailableUpdate& update);
    void applySceneDiskCacheSetting();
    void scheduleSessionSave();
    SessionState captureSessionState() const;
    void persistSessionAndPositions();
    void detachTabToNewWindow(int index);
    void updateRenderDiagnostics(ReaderTab* tab, bool onDoc, bool hasDoc);
    void refreshPowerMode(bool force = false);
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
    int presentationPrevPage_ = 0;
    double presentationPrevZoom_ = 1.0;
    double presentationPrevScrollX_ = 0.0;
    double presentationPrevScrollY_ = 0.0;
    QString presentationPrevSidebar_ = QStringLiteral("thumbnails");
    QVector<SessionTabState> closedTabs_;
    QVector<QPointer<EditorWindow>> editorWindows_;
    bool tabDragActive_ = false;
    int tabDragIndex_ = -1;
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
    QToolBar* commandBar_ = nullptr;
    QToolButton* themeRibbonBtn_ = nullptr;
    QToolButton* sidebarRibbonBtn_ = nullptr;
    QStackedWidget* stack_ = nullptr;
    HomePage* homePage_ = nullptr;
    DocumentTabs* tabs_ = nullptr;

    QAction* reopenTabAct_ = nullptr;
    QAction* openAct_ = nullptr;
    QAction* newTabAct_ = nullptr;
    QAction* newWindowAct_ = nullptr;
    QAction* printAct_ = nullptr;
    QAction* openEditorAct_ = nullptr;
    QAction* exportPdfAct_ = nullptr;
    QAction* homeAct_ = nullptr;
    QAction* openLocationAct_ = nullptr;
    QAction* preferencesAct_ = nullptr;
    QAction* closeTabAct_ = nullptr;
    QAction* quitAct_ = nullptr;

    QAction* copyAct_ = nullptr;
    QAction* copyReadingOrderAct_ = nullptr;
    QAction* selectAllAct_ = nullptr;
    QAction* highlightAct_ = nullptr;
    QAction* noteAct_ = nullptr;
    QAction* annotUndoAct_ = nullptr;
    QAction* annotRedoAct_ = nullptr;
    QAction* annotSaveAct_ = nullptr;
    QAction* annotSaveAsAct_ = nullptr;
    QAction* annotSidecarAct_ = nullptr;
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
    QAction* pdfToImagesAct_ = nullptr;
    QAction* imagesToPdfAct_ = nullptr;
    QAction* saveOptionsAct_ = nullptr;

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
    QAction* sidebarCycleAct_ = nullptr;
    QAction* commandBarToggleAct_ = nullptr;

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

    QShortcut* fullscreenExitShortcut_ = nullptr;
    QShortcut* presentationExitShortcut_ = nullptr;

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
