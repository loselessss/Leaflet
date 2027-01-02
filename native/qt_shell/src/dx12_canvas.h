#pragma once

#include "d2d_api.h"
#include "form_popup.h"
#include "pdf_bridge.h"
#include "settings_store.h"

#include <QElapsedTimer>
#include <QHash>
#include <QImage>
#include <QMetaMethod>
#include <QPointF>
#include <QRectF>
#include <QSet>
#include <QSizeF>
#include <QTimer>
#include <QVector>
#include <QWidget>
#include <QWinEventNotifier>
#include <atomic>
#include <memory>

class SceneService;

class Dx12Canvas : public QWidget {
    Q_OBJECT
public:
    enum class ToolMode {
        TextSelect,
        HandPan,
    };

    enum class EditOverlayMode {
        None,
        ClickText,
        AddText,
        DragCrop,
        DragRedact,
        PlaceStamp,
        ArrangeObjects,
        DrawAnnotRect,
        DrawAnnotArrow,
        DrawAnnotInk,
    };

    struct CanvasEditorObject {
        QString id;
        QString kind; // "rectangle" or "image"
        QRectF rect;  // PDF display coords
        bool existing = false;
        QColor strokeColor = QColor(38, 99, 235);
        bool hasFill = false;
        QColor fillColor = QColor(255, 255, 255);
        double lineWidth = 1.5;
    };

    struct SearchHit {
        int pageIndex = 0;
        QRectF rect;
    };

    explicit Dx12Canvas(SceneService* service, QWidget* parent = nullptr);
    ~Dx12Canvas() override;

    QPaintEngine* paintEngine() const override { return nullptr; }

    void setDocument(const QString& path, const PdfInfo& info);
    void updateDocumentInPlace(const QString& path, const PdfInfo& info, int changedPage = -1);
    void clearDocument();

    bool hasDocument() const { return !pdfPath_.isEmpty() && !pageSizes_.isEmpty(); }
    QString pdfPath() const { return pdfPath_; }
    int pageCount() const { return pageSizes_.size(); }
    QSizeF pageSize(int index) const {
        return (index >= 0 && index < pageSizes_.size()) ? pageSizes_[index] : QSizeF(595.0, 842.0);
    }
    int currentPage() const { return currentPage_; }
    QVector<int> visiblePages() const;
    double zoom() const { return zoom_; }
    int viewRotation() const { return viewRotation_; }
    bool isTwoPageMode() const { return twoPageMode_; }
    bool isContinuousScroll() const { return continuousScroll_; }
    bool isPresentationMode() const { return presentationMode_; }
    bool isCpuMode() const { return cpuMode_; }
    bool isGpuHardwareAvailable() const;
    void setMemoryCacheLimitMb(int mb);
    int memoryCacheLimitMb() const { return memoryCacheLimitMb_; }
    void clearRenderCache();
    void setDisplayColor(const QString& mode);
    qint64 videoUsage() const;
    bool isCmyk() const { return isCmyk_; }
    bool isEpub() const { return isEpub_; }
    void setEpubNativeThemeActive(bool active);
    ToolMode toolMode() const { return toolMode_; }
    bool isDarkTheme() const { return darkTheme_; }
    bool isDocumentNight() const { return documentNight_; }
    QString selectedText() const { return selectedText_; }
    QString backendLabel() const { return backendLabel_; }
    QString adapterName() const { return adapterName_; }
    bool isDx12() const { return isDx12_; }
    bool isCurrentPageCpuFallback() const;
    QString currentPageFallbackReason() const;
    bool isCurrentPageGpuReady() const;
    QString activeRenderDeviceLabel() const;

    void setCpuMode(bool cpu);
    void setPowerSaver(bool enabled);
    bool powerSaver() const { return powerSaver_; }
    void setToolMode(ToolMode mode);
    void setDarkTheme(bool dark);
    void setDocumentNight(bool enabled);
    void rotateViewCw();
    void rotateViewCcw();
    void setTwoPageMode(bool enabled);
    void setContinuousScroll(bool enabled);
    void setPresentationMode(bool enabled);
    void selectAllOnCurrentPage();

    void setZoom(double z, const QPointF* anchorViewportPos = nullptr);
    void fitWidth();
    void fitPage();
    void actualSize();

    struct DetectedDisplayInfo {
        double physWpx = 0.0;
        double physHpx = 0.0;
        double dpr = 1.0;
        double edidDiagonalInches = 0.0;
        QString detectedAspect;
        double edidDpi = 0.0;
        bool hasValidEdid = false;
    };
    static QString monitorCalibrationKey(const QScreen* scr);
    static DetectedDisplayInfo inspectScreenDisplay(const QScreen* scr);
    static double computeEffectivePhysicalDpi(
        const QScreen* scr, const DisplayCalibration* overrideCal = nullptr);
    void setDisplayCalibrations(const QHash<QString, DisplayCalibration>& map);
    QHash<QString, DisplayCalibration> displayCalibrations() const { return displayCalibrations_; }
    bool isGridVisible() const { return gridVisible_; }
    void setGridVisible(bool visible);
    QRectF activePageViewportRect() const;
    void goToPage(int pageIndex);
    double scrollX() const { return scrollX_; }
    double scrollY() const { return scrollY_; }
    void setScrollX(double x);
    void setScrollY(double y);
    void applyViewState(int page, double zoom, double scrollX, double scrollY, bool twoPage, int rotation);
    QRectF currentPageVisibleFraction() const;
    void centerOnPageFraction(int pageIndex, const QPointF& normCenter);

    void copySelection();
    void copyReadingOrderSelection();
    void clearSelection();
    int selectionPage() const { return selectionPage_; }
    QVector<QRectF> selectionRects() const { return selectionRects_; }
    void setNotePlacementMode(bool enabled);
    bool isNotePlacementMode() const { return notePlacementMode_; }
    void setEditOverlayMode(EditOverlayMode mode);
    EditOverlayMode editOverlayMode() const { return editOverlayMode_; }
    void setEditorDoubleClickTextEnabled(bool enabled) { editorDoubleClickText_ = enabled; }
    void setFormWidgets(const QVector<PdfFormWidget>& widgets, bool editable);
    void clearFormWidgets();
    void setFormHighlightEnabled(bool enabled);
    bool isFormHighlightEnabled() const { return formHighlightEnabled_; }
    void setStampPreview(const QImage& rgbaImage, double opacity);
    void clearStampPreview();
    void setEditorObjects(int pageIndex, const QVector<CanvasEditorObject>& objects);
    void setSelectedObjectId(const QString& id);
    void setObjectSnapping(bool enabled);
    void setObjectAspectLocked(bool locked);
    QRect pageRectToGlobalRect(int pageIndex, const QRectF& pageRect) const;
    QRect pageRectToCanvasRect(int pageIndex, const QRectF& pageRect) const;
    void setActiveAnnotationHighlight(int pageIndex, const QRectF& pageRect);
    void clearActiveAnnotationHighlight();
    void selectAnnotation(const PdfAnnot& annot);
    void clearSelectedAnnotation();
    bool hasSelectedAnnotation() const { return selectedAnnotValid_; }
    PdfAnnot selectedAnnotation() const { return selectedAnnot_; }
    void setAnnotDrawStyle(const QColor& color, float widthPt, float opacity);
    void invalidatePageAnnotsCache();
    std::int32_t lastSharpRequestHr() const { return lastSharpRequestHr_; }
    bool hasBaseScene(int pageIndex) const { return baseSceneCache_.contains(pageIndex); }
    bool annotAtViewportPos(const QPointF& vpPos, int& outPage, PdfAnnot& outAnnot, bool syncFallback = false) const;
    bool hasSplitAnnotationSignalsConnected() const {
        return isSignalConnected(QMetaMethod::fromSignal(&Dx12Canvas::annotEditRequested)) &&
               isSignalConnected(QMetaMethod::fromSignal(&Dx12Canvas::annotDeleteRequested)) &&
               isSignalConnected(QMetaMethod::fromSignal(&Dx12Canvas::exitPresentationRequested));
    }

    void setSearchHighlights(const QVector<SearchHit>& hits, int activeIndex);
    void scrollToSearchHit(int index);

    void handleCpuRendered(int generation, int pageIndex, double scale, const QImage& image);
    void handleCpuSharpRendered(
        int generation, int pageIndex, double scale, const QRectF& actualPageRect, const QImage& image);
    void handleNightMaskReady(int generation, int pageIndex, bool skipped, const QImage& mask);

signals:
    void pageChanged(int pageIndex);
    void zoomChanged(double zoom);
    void viewRotationChanged(int degrees);
    void toolModeChanged(ToolMode mode);
    void selectionChanged(const QString& text);
    void scrollMetricsChanged(int maxX, int valX, int pageX, int maxY, int valY, int pageY);
    void viewportFractionChanged(int pageIndex, const QRectF& normRect);
    void diagnosticsChanged(const QString& backend, const QString& adapter, bool isDx12);
    void firstFrameRendered(
        const QString& backend, const QString& adapter, bool isDx12,
        bool gpuScene, const QString& fallbackReason);
    void statusMessage(const QString& message);
    void cpuPageRendered(int pageIndex, const QImage& image);
    void linkActivated(const PdfLink& link);
    void notePlaceRequested(int pageIndex, const QPointF& pagePt);
    void editClickTextRequested(int pageIndex, const QPointF& pagePt);
    void editDoubleClickTextRequested(int pageIndex, const QPointF& pagePt);
    void editAddTextRequested(int pageIndex, const QPointF& pagePt);
    void editCropRectSelected(int pageIndex, const QRectF& normFractions);
    void editRedactRectSelected(int pageIndex, const QRectF& pageRect);
    void editOverlayModeChanged(EditOverlayMode mode);
    void formWidgetClicked(const PdfFormWidget& widget, const QRect& globalRect);
    void stampRectSelected(int pageIndex, const QRectF& pageRect);
    void objectSelected(int pageIndex, const CanvasEditorObject& obj);
    void objectGeometryCommitted(int pageIndex, const QString& id, const QRectF& newRect);
    void objectDeleteRequested(int pageIndex, const QString& id);
    void objectReplaceImageRequested(int pageIndex, const QString& id);
    void annotRectDrawn(int pageIndex, const QRectF& pageRect);
    void annotArrowDrawn(int pageIndex, const QPointF& startPt, const QPointF& endPt);
    void annotInkDrawn(int pageIndex, const QVector<QPointF>& strokePts);
    void highlightSelectionRequested();
    void highlightWithNoteRequested();
    void underlineSelectionRequested();
    void strikeoutSelectionRequested();
    void quickNoteAtRequested(int pageIndex, const QPointF& pagePt);
    void annotDrawModeRequested(EditOverlayMode mode);
    void addBookmarkRequested();
    void noteAnnotClicked(const PdfAnnot& annot);
    void annotEditRequested(const PdfAnnot& annot);
    void annotDeleteRequested(const PdfAnnot& annot);
    void annotSelectionChanged(bool selected, const PdfAnnot& annot);
    void navigateBackRequested();
    void navigateForwardRequested();
    void exitPresentationRequested();
    void cursorViewportMoved(const QPointF& pos);
    void viewportResized();

protected:
    bool event(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void leaveEvent(QEvent* event) override;

private slots:
    void onSceneReady(
        int generation, int pageIndex, double scale, const QRectF& viewport,
        bool hasImageDownsample, const QByteArray& lfsc, quint32 commands);
    void onSceneFailed(int generation, int pageIndex, double scale, const QString& reason);
    void onSharpSignaled();
    void onSettleTimeout();

private:
    struct PageRect {
        int index = 0;
        double left = 0.0;
        double top = 0.0;
        double width = 0.0;
        double height = 0.0;
    };

    struct SceneEntry {
        void* scene = nullptr;
        double compiledScale = 1.0;
        double pageWidth = 0.0;
        double pageHeight = 0.0;
        qint64 lastUsed = 0;
        bool hasImageDownsample = false;
        QRectF compiledViewport;
        double failedRefineScale = 0.0;
    };

    struct BitmapEntry {
        void* bitmap = nullptr;
        double scale = 1.0;
        double effectiveScale = 1.0;
        qint64 lastUsed = 0;
    };

    struct CpuSharpEntry {
        void* bitmap = nullptr;
        double scale = 1.0;
        QRectF pageRect;
        qint64 lastUsed = 0;
    };

    struct NightMaskEntry {
        void* bitmap = nullptr;
        bool skipped = false;
        qint64 lastUsed = 0;
    };

    void ensureSurface();
    void releaseSurface();
    void releaseSurfaceResources();
    void releaseDocumentResources();
    void evictPageResources(int pageIndex);
    void evictScenesIfNeeded(int maxKeep = 6);
    void evictBitmapsIfNeeded(int maxKeep = 6);
    void evictCpuSharpIfNeeded(int maxKeep = 4);
    void evictNightMasksIfNeeded(int maxKeep = 8);
    void clampScroll();
    double totalContentHeight() const;
    double maxContentWidth() const;
    QVector<PageRect> computeLayout() const;
    int primaryVisiblePage(const QVector<PageRect>& rects) const;
    void requestCpuPage(int pageIndex, double scale);
    void requestCpuSharp(int pageIndex, double scale, const QRectF& pageClip);
    void requestGpuPage(
        int pageIndex, double scale, bool foreground, const QRectF& viewport = QRectF());
    QRectF visiblePageRectFor(const PageRect& r) const;
    void requestNightMask(int pageIndex);
    void markMotion();
    void emitScrollMetrics();
    bool viewportToPagePoint(const QPointF& vpPos, int& outPage, QPointF& outPagePt) const;
    const QVector<PdfLink>& linksForPage(int pageIndex, bool syncFallback = false) const;
    bool linkAtViewportPos(const QPointF& vpPos, int& outPage, PdfLink& outLink, bool syncFallback = false) const;
    const QVector<PdfAnnot>& annotsForPage(int pageIndex, bool syncFallback = false) const;
    void updateDefaultCursor();
    void updateSelectionTo(const QPointF& vpPos, bool force);

    QSizeF displayPageSize(int pageIndex) const;
    SpdfD2DTransform pageTransform(const PageRect& r) const;
    QPointF pageToViewport(const PageRect& r, const QPointF& pagePt) const;
    QPointF viewportToPage(const PageRect& r, const QPointF& vpPt) const;
    QRectF pageRectToViewport(const PageRect& r, const QRectF& pageRect) const;

    SceneService* service_ = nullptr;
    void* surface_ = nullptr;
    SpdfD2DInfo info_{};
    quint32 surfaceW_ = 0;
    quint32 surfaceH_ = 0;
    float surfaceDpi_ = 96.0f;
    void* sharpEventHandle_ = nullptr;
    QWinEventNotifier* sharpNotifier_ = nullptr;

    QString pdfPath_;
    QVector<QSizeF> pageSizes_;
    bool isEpub_ = false;
    bool epubNativeThemeActive_ = false;
    bool documentCmyk_ = false;
    bool isCmyk_ = false;
    bool cpuMode_ = false;
    int memoryCacheLimitMb_ = 0;
    ToolMode toolMode_ = ToolMode::TextSelect;
    bool darkTheme_ = false;
    bool documentNight_ = false;
    bool nightLutUploaded_ = false;
    int viewRotation_ = 0;
    bool twoPageMode_ = false;
    bool continuousScroll_ = true;
    bool presentationMode_ = false;

    int generation_ = 1;
    std::shared_ptr<std::atomic<int>> genToken_;
    int currentPage_ = 0;
    double zoom_ = 1.0;
    double scrollX_ = 0.0;
    double scrollY_ = 0.0;
    bool panning_ = false;
    bool spacePressed_ = false;
    QPointF lastPanPos_;
    bool inMotion_ = false;
    bool firstFrameEmitted_ = false;
    bool pendingInitialFitWidth_ = false;
    struct PendingViewRestore {
        bool active = false;
        int page = 0;
        double zoom = 1.0;
        double scrollX = 0.0;
        double scrollY = 0.0;
        bool twoPage = false;
        int rotation = 0;
    } pendingViewRestore_;

    bool selecting_ = false;
    bool notePlacementMode_ = false;
    bool editorDoubleClickText_ = false;
    EditOverlayMode editOverlayMode_ = EditOverlayMode::None;
    bool cropDragging_ = false;
    int cropDragPage_ = -1;
    QPointF cropStartPagePt_;
    QPointF cropCurrentPagePt_;
    bool redactDragging_ = false;
    int redactDragPage_ = -1;
    QPointF redactStartPagePt_;
    QPointF redactCurrentPagePt_;

    bool annotDrawing_ = false;
    int annotDrawPage_ = -1;
    QPointF annotDrawStartPt_;
    QPointF annotDrawCurPt_;
    QVector<QPointF> annotInkPts_;

    QHash<int, QVector<PdfFormWidget>> formWidgetsByPage_;
    bool formEditable_ = false;
    bool formHighlightEnabled_ = true;
    int hoveredWidgetPage_ = -1;
    int hoveredWidgetXref_ = -1;
    bool pressedWidgetValid_ = false;
    PdfFormWidget pressedWidget_;
    QPointF pressedWidgetVp_;

    QImage stampPreviewImg_;
    void* stampPreviewBmp_ = nullptr;
    void* annotPreviewBmp_ = nullptr;
    double stampPreviewOpacity_ = 1.0;
    int stampHoverPage_ = -1;
    QPointF stampHoverPagePt_;
    bool stampDragging_ = false;
    bool stampDragFreeform_ = false;
    int stampDragPage_ = -1;
    QPointF stampStartPagePt_;
    QPointF stampCurrentPagePt_;

    int editorObjectsPage_ = -1;
    QVector<CanvasEditorObject> editorObjects_;
    QString selectedObjectId_;
    QString hoveredObjectId_;
    int hoveredObjHandle_ = 0; // 0=none, 1=body, 2=tl, 3=tr, 4=bl, 5=br, 6=top, 7=bottom, 8=left, 9=right
    bool objectSnapping_ = true;
    bool objectAspectLocked_ = false;
    int objDragMode_ = 0; // 0=none, 1=move, 2=tl, 3=tr, 4=bl, 5=br, 6=top, 7=bottom, 8=left, 9=right
    QPointF objDragStartPt_;
    QRectF objDragOrigRect_;
    QRectF objDragCurRect_;
    QVector<QPair<bool, double>> snapGuides_; // (isVertical, pageCoord)
    int hitTestObjectHandle(const QRectF& rr, const QPointF& pagePt, double tol) const;

    int selectionPage_ = -1;
    QPointF selectAnchorPage_;
    QPointF selectEndPage_;
    QPointF selectAnchorVp_;
    QVector<QRectF> selectionRects_;
    QString selectedText_;
    QElapsedTimer selectThrottle_;
    QElapsedTimer singlePageWheelTimer_;
    double singlePageWheelAccum_ = 0.0;

    mutable QHash<int, QVector<PdfLink>> pageLinksCache_;
    mutable QSet<int> pendingLinkPages_;
    int linkLoadGen_ = 0;
    int hoveredLinkPage_ = -1;
    QRectF hoveredLinkRect_;
    mutable QHash<int, QVector<PdfAnnot>> pageAnnotsCache_;
    mutable QSet<int> pendingAnnotPages_;
    int annotLoadGen_ = 0;
    int hoveredAnnotPage_ = -1;
    int hoveredAnnotXref_ = -1;
    QString hoveredAnnotNm_;
    bool pressedAnnotValid_ = false;
    PdfAnnot pressedAnnot_;
    QPointF pressedAnnotVp_;
    int activeAnnotPage_ = -1;
    QRectF activeAnnotRect_;
    bool selectedAnnotValid_ = false;
    PdfAnnot selectedAnnot_;
    QColor annotDrawColor_{0xDC, 0x26, 0x26};
    float annotDrawWidth_ = 2.0f;
    float annotDrawOpacity_ = 1.0f;

    QVector<SearchHit> searchHits_;
    int activeSearchIndex_ = -1;

    QString backendLabel_ = QStringLiteral("GPU");
    QString adapterName_;
    bool isDx12_ = false;

    qint64 useTick_ = 0;
    QHash<int, SceneEntry> sceneCache_;
    QHash<int, SceneEntry> baseSceneCache_;
    int overviewPage_ = -1;
    std::int32_t lastSharpRequestHr_ = 1;
    QHash<int, BitmapEntry> bitmapCache_;
    QHash<int, CpuSharpEntry> cpuSharpCache_;
    QHash<int, NightMaskEntry> nightMaskCache_;
    QSet<int> pendingGpu_;
    QSet<int> pendingCpu_;
    QSet<int> pendingCpuSharp_;
    QSet<int> pendingNight_;
    QSet<int> dirtyPages_;
    QSet<int> gpuUnsupportedPages_;
    QHash<int, QString> gpuFallbackReasons_;

    int settleIntervalMs() const { return powerSaver_ ? 260 : 120; }
    bool powerSaver_ = false;
    bool gridVisible_ = false;
    QHash<QString, DisplayCalibration> displayCalibrations_;
    QTimer settleTimer_;
    bool sharpRequested_ = false;
};
