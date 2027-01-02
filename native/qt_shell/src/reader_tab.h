#pragma once

#include "dx12_canvas.h"
#include "form_popup.h"
#include "pdf_bridge.h"
#include "settings_store.h"
#include "signature_dialog.h"

#include <QImage>
#include <QJsonArray>
#include <QPointer>
#include <QProcess>
#include <QSet>
#include <QString>
#include <QTemporaryDir>
#include <QTimer>
#include <QVector>
#include <QWidget>
#include <atomic>
#include <memory>

class QComboBox;
class QFileSystemWatcher;
class QFrame;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QScrollBar;
class QSplitter;
class QStackedWidget;
class QToolButton;
class QTreeWidget;
class QVBoxLayout;
class EditorWindow;
class AnnotationManagerDialog;
class SceneService;
class ThumbnailList;
class OutlineTreeWidget;
class CanvasRulerWidget;

class ReaderTab : public QWidget {
    Q_OBJECT
public:
    struct InMemoryOcrItem {
        QRectF rect;
        QString text;
    };

    enum class SplitMode {
        None,
        Horizontal,
        Vertical,
    };

    explicit ReaderTab(
        SceneService* service, int sidebarWidth, bool cpuDefault, bool darkTheme, bool docNight,
        QWidget* parent = nullptr);
    ~ReaderTab() override;

    bool openPath(const QString& path, QString* errorOut = nullptr);
    void setInitialPage0Preview(const QImage& preview) { seededPage0Thumb_ = preview; }
    ReadingPosition captureViewState() const;
    void applyViewState(const ReadingPosition& pos);
    Dx12Canvas* canvas() const { return canvas_; }
    Dx12Canvas* secondaryCanvas() const { return secondaryCanvas_; }
    void setSplitMode(SplitMode mode);
    SplitMode splitMode() const { return splitMode_; }
    QString displayPath() const { return displayPath_; }
    QString renderPdfPath() const { return renderPdfPath_; }
    bool isHwpx() const { return isHwpx_; }
    bool isEpub() const { return isEpub_; }
    QString hancomLabel() const { return hancomLabel_; }
    bool isPreparing() const { return preparing_; }
    QString tabTitle(const QString& badgeMode = QStringLiteral("color_device")) const;

    void setSidebarVisible(bool visible);
    bool isSidebarVisible() const;
    QString sidebarMode() const { return sidebarMode_; }
    void setSidebarMode(const QString& mode);
    void setPresentationChromeHidden(bool hidden);
    bool isInfoBannerVisible() const;
    void setRulersVisible(bool visible);
    bool areRulersVisible() const { return rulersVisible_; }
    void setGridVisible(bool visible);
    bool isGridVisible() const { return canvas_ && canvas_->isGridVisible(); }
    void syncRulers();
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
    void applyFormWidgets(int gen, const QVector<PdfFormWidget>& widgets, bool editable,
                          const QString& pdfaLabel = QString(),
                          const QString& editRestrictionReason = QString());
    QString pdfaLabel() const { return pdfaLabel_; }
    QString editRestrictionReason() const { return editRestrictionReason_; }
    bool isPdfA() const { return !pdfaLabel_.isEmpty(); }
    bool isPdfAProtected() const { return !pdfaLabel_.isEmpty() && !pdfaUnlocked_; }
    void unlockPdfAEditing();
    void applySearchResults(int gen, const QVector<Dx12Canvas::SearchHit>& hits, bool likelyScanned = false);
    void applySearchProgress(int gen, int donePages, int totalPages);
    bool applyInPlaceEdit(const QJsonArray& ops, const QString& successStatus, bool reloadDocument = true);
    void highlightSelection();
    void highlightSelectionWithNote();
    void underlineSelection();
    void strikeoutSelection();
    void addQuickNoteAt(int page, const QPointF& pagePt);
    void startAnnotDrawMode(Dx12Canvas::EditOverlayMode mode);
    Dx12Canvas::EditOverlayMode activeAnnotDrawMode() const;
    bool hasSelectedAnnotation() const;
    PdfAnnot selectedAnnotation() const;
    void applyAnnotStyleForKind(const QString& kind, const AnnotStyle& style);
    void updateSelectedAnnotStyle(const QColor& color, double widthPt, double opacity);
    void editSelectedAnnotationNote();
    void deleteSelectedAnnotation();
    void exportAnnotationsSummary();
    void refreshAnnotationSidebar();
    void startNotePlacement();
    void startSignaturePlacement();
    void setFormHighlightEnabled(bool enabled);
    bool isFormHighlightEnabled() const;
    void setEmbeddedInEditor(bool embedded) { embeddedInEditor_ = embedded; }
    EditorWindow* embeddedEditor() const;
    bool isEditing() const;
    void attachEditor(EditorWindow* editor);
    void detachEditor();
    void openAnnotationManager();
    bool locateTextAndHighlight(const QString& needle);
    bool openDockedHwpxEditor();
    void closeDockedHwpxEditor();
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
    void exportEpubToPdf();
    void reloadFromDiskPreservingView();
    bool reloadEditedPdf(const QString& pdfPath, int editedPage = -1, QString* errorOut = nullptr);
    void runSearchForSmoke(const QString& query);
    void setSearchThumbnailFilter(bool enabled);
    void syncSearchHitRotation();
    bool isSearchOcrOfferVisible() const;
    int searchHitCount() const { return searchHits_.size(); }
    int inMemoryOcrPageCount() const { return inMemoryOcrByPage_.size(); }
    int visibleThumbnailCount() const;
    int renderedVisibleThumbnailCount() const;

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

signals:
    void tabUpdated();
    void openFailed(const QString& message);
    void sidebarModeChanged(const QString& mode);
    void sidebarWidthChanged(int width);
    void requestOcr();
    void exitPresentationRequested();
    void annotSelectionChanged(bool selected, const PdfAnnot& annot);

private:
    bool openPdfInternal(const QString& pdfPath, QString* errorOut);
    bool startHwpxConversion(const QString& hwpxPath, QString* errorOut);
    void buildEpubBar(QWidget* parent, QVBoxLayout* rightVBox);
    void applyEpubBarTheme(bool dark);
    void syncEpubBarControls();
    void computeEpubPageSize(float& outW, float& outH) const;
    bool effectiveEpubDarkTheme() const;
    void applyEpubRelayout(bool persistPrefs);
    void populateThumbnails();
    void syncThumbnailHighlight();
    void requestVisibleThumbnails();
    void startOutlineLoad();
    void updateOutlineEditability();
    void syncOutlineToPage(int page);
    void commitOutlineDragOrder();
    void editCanvasAnnotation(const PdfAnnot& annot);
    void deleteCanvasAnnotation(const PdfAnnot& annot);
    void startInMemorySearchOcr();
    void cancelInMemorySearchOcr();
    void startFormWidgetLoad();
    void updateInfoBanner();
    void runSearch();
    void updateSearchCountLabel();
    void updateSearchThumbnailOverlay();
    void applySearchThumbnailFilter();
    void recordHistory(int pageIndex);
    void onOutlineContextMenu(const QPoint& pos);
    void syncScrollbars(int maxX, int valX, int pageX, int maxY, int valY, int pageY);

    SceneService* service_ = nullptr;
    QStackedWidget* modeStack_ = nullptr;
    QWidget* readerPage_ = nullptr;
    QPointer<EditorWindow> embeddedEditor_;
    QPointer<QWidget> hwpxEditorPanel_;
    QPointer<AnnotationManagerDialog> annotManager_;
    bool darkTheme_ = false;
    bool docNight_ = false;
    QSplitter* splitter_ = nullptr;
    QFrame* infoBanner_ = nullptr;
    QLabel* infoBannerLabel_ = nullptr;
    QToolButton* infoBannerActionBtn_ = nullptr;
    QToolButton* infoBannerToggleBtn_ = nullptr;
    QToolButton* infoBannerCloseBtn_ = nullptr;
    QWidget* sidebarContainer_ = nullptr;
    QWidget* sidebarHeader_ = nullptr;
    QToolButton* sidebarTitleBtn_ = nullptr;
    QToolButton* sidebarCloseBtn_ = nullptr;
    QStackedWidget* sidebarStack_ = nullptr;
    ThumbnailList* thumbs_ = nullptr;
    QListWidget* pageList_ = nullptr;
    OutlineTreeWidget* outlineTree_ = nullptr;
    QListWidget* searchResultList_ = nullptr;
    QWidget* annotSidebarWidget_ = nullptr;
    QListWidget* annotSidebarList_ = nullptr;
    std::shared_ptr<std::atomic<int>> annotSidebarGenToken_;
    QSplitter* splitViewSplitter_ = nullptr;
    QWidget* secondaryPane_ = nullptr;
    Dx12Canvas* secondaryCanvas_ = nullptr;
    QScrollBar* vScroll2_ = nullptr;
    QScrollBar* hScroll2_ = nullptr;
    SplitMode splitMode_ = SplitMode::None;
    Dx12Canvas* canvas_ = nullptr;
    QLabel* rulerCorner_ = nullptr;
    CanvasRulerWidget* hRuler_ = nullptr;
    CanvasRulerWidget* vRuler_ = nullptr;
    bool rulersVisible_ = false;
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
    QPushButton* searchTempOcrBtn_ = nullptr;
    QPushButton* searchOcrBtn_ = nullptr;
    QHash<int, QVector<InMemoryOcrItem>> inMemoryOcrByPage_;
    QPointer<QProcess> searchOcrProc_;
    QByteArray searchOcrLineBuf_;
    int searchOcrTotalPages_ = 0;
    int searchOcrDonePages_ = 0;
    QTimer searchDebounce_;
    QString lastSearchedQuery_;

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
    QVector<PdfFormWidget> formWidgets_;
    QString pdfaLabel_;
    QString editRestrictionReason_;
    bool pdfaUnlocked_ = false;
    bool pdfaBannerDismissed_ = false;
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
    bool isEpub_ = false;
    EpubLayout epubLayout_;
    bool epubAutoReflow_ = true;
    bool epubRelayouting_ = false;
    QWidget* epubBar_ = nullptr;
    QLabel* epubFontLabel_ = nullptr;
    QToolButton* epubFontMinusBtn_ = nullptr;
    QToolButton* epubFontPlusBtn_ = nullptr;
    QComboBox* epubMarginCombo_ = nullptr;
    QComboBox* epubThemeCombo_ = nullptr;
    QToolButton* epubAutoReflowBtn_ = nullptr;
    QToolButton* epubExportPdfBtn_ = nullptr;
    QTimer epubResizeTimer_;
    bool preparing_ = false;
    std::shared_ptr<QTemporaryDir> hwpxTempDir_;
    QProcess* rhwpProcess_ = nullptr;
    QFileSystemWatcher* hwpxWatcher_ = nullptr;
    bool hwpxTimerWired_ = false;
    QTimer hwpxReloadTimer_;
    ReadingPosition hwpxSavedView_;

    QVector<int> navHistory_;
    int navHistoryIdx_ = -1;
    bool navigatingHistory_ = false;

    int thumbGen_ = 0;
    std::shared_ptr<std::atomic<int>> thumbGenToken_;
    QSet<int> requestedThumbs_;
    QList<int> thumbLruOrder_;
    qint64 thumbCacheBytes_ = 0;
    static constexpr qint64 kMaxThumbCacheBytes = 48LL * 1024 * 1024;
    QImage seededPage0Thumb_;
    int outlineGen_ = 0;
    bool populatingOutline_ = false;
    int searchGen_ = 0;
    std::shared_ptr<std::atomic<int>> searchGenToken_;
    QVector<Dx12Canvas::SearchHit> searchHits_;
    int currentHitIndex_ = -1;
};

