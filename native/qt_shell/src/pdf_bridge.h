#pragma once

#include <QByteArray>
#include <QColor>
#include <QHash>
#include <QImage>
#include <QMutex>
#include <QPointF>
#include <QRectF>
#include <QSizeF>
#include <QString>
#include <QVector>

struct PdfInfo {
    bool ok = false;
    bool needsPassword = false;
    bool isCmyk = false;
    int pageCount = 0;
    QVector<QSizeF> pageSizes;
    QString error;
};

struct PdfOutlineItem {
    int level = 1;
    QString title;
    int page = -1;
};

struct PdfSelection {
    QVector<QRectF> rects;
    QString text;
};

struct PdfLink {
    QRectF rect;
    bool external = false;
    QString uri;
    int targetPage = -1;
};

struct PdfWordHit {
    QRectF rect;
    QString text;
};

struct PdfAnnot {
    int pageIndex = 0;
    int xref = 0;
    QString nm;
    QString type;
    QRectF rect;
    QVector<QRectF> quads;
    QString contents;
    QString author;
    QString quote;
    QColor color;
    float borderWidth = 2.0f;
    float opacity = 1.0f;
};

struct PdfSearchHit {
    int pageIndex = 0;
    QRectF rect;
};

struct PdfClipRender {
    QImage image;
    QRectF actualPageRect;
};

struct EpubLayout {
    bool enabled = false;
    float width = 520.0f;
    float height = 740.0f;
    float fontSize = 13.0f;
    int marginPt = 36;
    QString theme = QStringLiteral("auto");
};

QString buildEpubUserCss(const EpubLayout& layout, bool darkTheme);

class PdfBridge {
public:
    static PdfBridge& instance();
    void setThreadProof(bool enabled) const { if (proof_) proof_(enabled); }

    bool isLoaded() const { return loaded_; }
    QString loadError() const { return loadError_; }
    QString bridgeDllPath() const { return bridgeDll_; }
    QString mupdfDllPath() const { return mupdfDll_; }
    QString mupdfVersion() const { return mupdfVersion_; }

    PdfInfo inspect(const QString& pdfPath) const;
    bool isEncrypted(const QString& pdfPath) const;
    bool authenticate(const QString& pdfPath, const QString& password) const;
    bool canCopy(const QString& pdfPath) const;
    bool canPrint(const QString& pdfPath) const;
    QString passwordFor(const QString& pdfPath) const;
    void propagatePassword(const QString& fromPath, const QString& toPath) const;
    QImage renderBgra(const QString& pdfPath, int pageIndex, float scale, int maxDim) const;
    QImage renderOverprintBgra(const QString& pdfPath, int pageIndex, float scale, int maxDim) const;
    PdfClipRender renderClipBgra(
        const QString& pdfPath, int pageIndex, float scale, const QRectF& pageClip, int maxDim) const;
    QVector<QRectF> searchPage(const QString& pdfPath, int pageIndex, const QString& query) const;
    void* openSearchDocument(const QString& pdfPath) const;
    QVector<PdfSearchHit> searchChunk(void* handle, const QString& query, int startPage, int endPage, int maxHits) const;
    void closeSearchDocument(void* handle) const;
    PdfSelection selectText(const QString& pdfPath, int pageIndex, QPointF a, QPointF b) const;
    QVector<PdfLink> pageLinks(const QString& pdfPath, int pageIndex) const;
    PdfWordHit wordAt(const QString& pdfPath, int pageIndex, QPointF pt) const;
    QString selectReadingOrderText(const QString& pdfPath, int pageIndex, QPointF a, QPointF b) const;
    QVector<PdfAnnot> pageAnnots(const QString& pdfPath, int pageIndex) const;
    QVector<PdfOutlineItem> outline(const QString& pdfPath) const;
    const QByteArray& luminosityLut(int* outEdge = nullptr) const;
    bool isReflowable(const QString& path) const;
    void setEpubLayout(const QString& path, float width, float height, float fontSize, const QString& userCss) const;
    QByteArray epubLayoutJsonFor(const QString& path) const;
    void evictDocument(const QString& path) const;
    PdfInfo relayoutEpub(
        const QString& path, int currentPage, float newW, float newH,
        float newFontSize, const QString& newCss, int* outNewPage) const;
    bool convertToPdf(const QString& path, const QString& outPdfPath, QString* errorOut = nullptr) const;
    QByteArray zipReadEntry(const QString& archivePath, const QString& entryName) const;
    QStringList zipListEntries(const QString& archivePath) const;
    QImage extractEmbeddedPreview(const QString& path, int maxDim) const;

private:
    PdfBridge();
    ~PdfBridge() = default;

    using VersionFn = const char*(*)() noexcept;
    using FreeFn = void(*)(void*) noexcept;
    using InspectFn = int(*)(const char*, int*, double*, int, int*, int*) noexcept;
    using IsEncryptedFn = int(*)(const char*) noexcept;
    using AuthFn = int(*)(const char*, const char*) noexcept;
    using HasPermFn = int(*)(const char*, int) noexcept;
    using RenderFn = int(*)(
        const char*, int, float, int, int*, int*, int*, unsigned char**) noexcept;

    QImage renderWithFn(RenderFn fn, const QString& pdfPath, int pageIndex, float scale, int maxDim) const;
    using RenderClipFn = int(*)(
        const char*, int, float, float, float, float, float, int,
        float*, int*, int*, int*, unsigned char**) noexcept;
    using SearchPageFn = int(*)(const char*, int, const char*, float*, int, int*) noexcept;
    using SearchOpenFn = void*(*)(const char*) noexcept;
    using SearchChunkFn = int(*)(void*, const char*, int, int, int, char**) noexcept;
    using SearchCloseFn = void(*)(void*) noexcept;
    using SelectTextFn = int(*)(
        const char*, int, float, float, float, float, float*, int, int*, char**) noexcept;
    using OutlineFn = int(*)(const char*, char**) noexcept;
    using PageJsonFn = int(*)(const char*, int, char**) noexcept;
    using WordAtFn = int(*)(const char*, int, float, float, float*, char**) noexcept;
    using ReadingOrderFn = int(*)(const char*, int, float, float, float, float, char**) noexcept;
    using LuminosityLutFn = int(*)(int, unsigned char**, int*) noexcept;
    using SetLayoutFn = int(*)(const char*, float, float, float, const char*) noexcept;
    using EvictDocFn = void(*)(const char*) noexcept;
    using IsReflowableFn = int(*)(const char*) noexcept;
    using RelayoutFn = int(*)(const char*, int, float, float, float, const char*, int*, int*, double*, int) noexcept;
    using ConvertToPdfFn = int(*)(const char*, const char*) noexcept;
    using ZipReadEntryFn = int(*)(const char*, const char*, unsigned char**, int*) noexcept;
    using ZipListEntriesFn = int(*)(const char*, char**, int*) noexcept;

    struct EpubLayoutEntry {
        float width = 520.0f;
        float height = 740.0f;
        float fontSize = 13.0f;
        QString userCss;
    };

    struct EncCacheEntry {
        qint64 size = -1;
        qint64 mtimeMs = -1;
        bool encrypted = false;
    };
    mutable QMutex encMu_;
    mutable QHash<QString, EncCacheEntry> encCache_;
    mutable QMutex layoutMu_;
    mutable QHash<QString, EpubLayoutEntry> epubLayouts_;
    mutable QMutex mu_;
    mutable QHash<QString, QString> passwords_;
    bool loaded_ = false;
    QString loadError_;
    QString bridgeDll_;
    QString mupdfDll_;
    QString mupdfVersion_;

    mutable bool lutBuilt_ = false;
    mutable int lutEdge_ = 0;
    mutable QByteArray lutBytes_;

    VersionFn fnVersion_ = nullptr;
    FreeFn fnFree_ = nullptr;
    InspectFn fnInspect_ = nullptr;
    IsEncryptedFn fnIsEncrypted_ = nullptr;
    AuthFn fnAuth_ = nullptr;
    HasPermFn fnHasPermission_ = nullptr;
    void (*proof_)(int) = nullptr;
    RenderFn fnRender_ = nullptr;
    RenderFn fnRenderOverprint_ = nullptr;
    RenderClipFn fnRenderClip_ = nullptr;
    SearchPageFn fnSearch_ = nullptr;
    SearchOpenFn fnSearchOpen_ = nullptr;
    SearchChunkFn fnSearchChunk_ = nullptr;
    SearchCloseFn fnSearchClose_ = nullptr;
    SelectTextFn fnSelect_ = nullptr;
    OutlineFn fnOutline_ = nullptr;
    PageJsonFn fnPageLinks_ = nullptr;
    WordAtFn fnWordAt_ = nullptr;
    ReadingOrderFn fnReadingOrder_ = nullptr;
    PageJsonFn fnPageAnnots_ = nullptr;
    LuminosityLutFn fnLuminosityLut_ = nullptr;
    SetLayoutFn fnSetLayout_ = nullptr;
    EvictDocFn fnEvictDoc_ = nullptr;
    IsReflowableFn fnIsReflowable_ = nullptr;
    RelayoutFn fnRelayout_ = nullptr;
    ConvertToPdfFn fnConvertToPdf_ = nullptr;
    ZipReadEntryFn fnZipReadEntry_ = nullptr;
    ZipListEntriesFn fnZipListEntries_ = nullptr;
};
