#pragma once
#include "fluent_icons.h"
#include "fluent_theme.h"
#include "i18n.h"
#include "pdf_bridge.h"

#include <QAction>
#include <QApplication>
#include <QColorDialog>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHideEvent>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMetaObject>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QShowEvent>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QTextEdit>
#include <QThreadPool>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <atomic>
#include <functional>
#include <memory>

class AnnotationTreeItem : public QTreeWidgetItem {
public:
    explicit AnnotationTreeItem(const QStringList& cols) : QTreeWidgetItem(cols) {}

    bool operator<(const QTreeWidgetItem& other) const override {
        const auto* tw = treeWidget();
        if (tw && tw->sortColumn() == 0) {
            const int lp = data(0, Qt::UserRole + 1).toInt();
            const int rp = other.data(0, Qt::UserRole + 1).toInt();
            if (lp != rp) return lp < rp;
            return data(0, Qt::UserRole + 2).toInt() < other.data(0, Qt::UserRole + 2).toInt();
        }
        return QTreeWidgetItem::operator<(other);
    }
};

class AnnotationManagerDialog : public QDialog {
public:
    struct State {
        bool editable = false;
        bool canUndo = false;
        bool canRedo = false;
        bool canSave = false;
    };

    struct Callbacks {
        std::function<QString()> pdfPath;
        std::function<QString()> displayPath;
        std::function<int()> pageCount;
        std::function<int()> currentPage;
        std::function<bool()> isHwpx;
        std::function<QVector<PdfAnnot>(QString* errOut)> loadHwpxMemos;
        std::function<bool(int memoIndex, const QString& newText)> onEditHwpxMemo;
        std::function<bool(int memoIndex)> onDeleteHwpxMemo;
        std::function<State()> state;
        std::function<void(int pageIndex, const QRectF& rect)> onJump;
        std::function<void(const QString& text)> onJumpText;
        std::function<void()> onExportSummary;
        std::function<void(const QJsonArray& ops, const QString& statusMsg)> onEdit;
        std::function<void()> onUndo;
        std::function<void()> onRedo;
        std::function<bool()> onSave;
        std::function<void(const QString& kind)> onStartDraw;
        std::function<void()> onClosed;
    };

    explicit AnnotationManagerDialog(Callbacks cb, bool darkTheme, QWidget* parent = nullptr)
        : QDialog(parent, Qt::Window | Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint)
        , cb_(std::move(cb))
        , darkTheme_(darkTheme) {
        setObjectName(QStringLiteral("annotationManager"));
        setModal(false);
        setAttribute(Qt::WA_DeleteOnClose, false);
        resize(860, 580);

        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(12, 12, 12, 12);
        layout->setSpacing(8);

        auto* filters = new QHBoxLayout();
        filters->setSpacing(6);
        searchEdit_ = new QLineEdit(this);
        searchEdit_->setPlaceholderText(trKo("내용, 하이라이트 텍스트 또는 작성자 검색"));
        searchEdit_->setClearButtonEnabled(true);
        filters->addWidget(searchEdit_, 1);

        kindFilter_ = new QComboBox(this);
        kindFilter_->setMinimumHeight(28);
        kindFilter_->setMinimumWidth(118);
        kindFilter_->addItem(trKo("전체 유형"), QStringLiteral("all"));
        kindFilter_->addItem(trKo("메모"), QStringLiteral("note"));
        kindFilter_->addItem(trKo("하이라이트"), QStringLiteral("highlight"));
        kindFilter_->addItem(trKo("사각형"), QStringLiteral("square"));
        kindFilter_->addItem(trKo("화살표 / 선"), QStringLiteral("line"));
        kindFilter_->addItem(trKo("자유 필기"), QStringLiteral("ink"));
        kindFilter_->addItem(trKo("기타 주석"), QStringLiteral("other"));
        filters->addWidget(kindFilter_);

        refreshBtn_ = new QPushButton(trKo("새로고침"), this);
        refreshBtn_->setAutoDefault(false);
        filters->addWidget(refreshBtn_);
        layout->addLayout(filters);

        auto* splitter = new QSplitter(Qt::Vertical, this);
        table_ = new QTreeWidget(splitter);
        table_->setObjectName(QStringLiteral("annotationTable"));
        table_->setRootIsDecorated(false);
        table_->setAlternatingRowColors(true);
        table_->setUniformRowHeights(true);
        table_->setContextMenuPolicy(Qt::CustomContextMenu);
        table_->setHeaderLabels({
            trKo("페이지"),
            trKo("유형"),
            trKo("내용 / 하이라이트 텍스트"),
            trKo("작성자"),
        });
        table_->setColumnWidth(0, 68);
        table_->setColumnWidth(1, 110);
        table_->setColumnWidth(2, 460);
        table_->setColumnWidth(3, 140);
        table_->header()->setStretchLastSection(true);
        splitter->addWidget(table_);

        details_ = new QTextEdit(splitter);
        details_->setObjectName(QStringLiteral("annotationDetails"));
        details_->setReadOnly(true);
        details_->setPlaceholderText(trKo("주석을 선택하면 전체 내용이 표시됩니다."));
        splitter->addWidget(details_);
        splitter->setSizes({350, 140});
        layout->addWidget(splitter, 1);

        countLabel_ = new QLabel(this);
        layout->addWidget(countLabel_);

        auto* styleRow = new QHBoxLayout();
        styleRow->setSpacing(4);
        styleLabel_ = new QLabel(trKo("스타일:"), this);
        styleRow->addWidget(styleLabel_);
        presetHexes_ = {
            QStringLiteral("#facc15"),
            QStringLiteral("#22c55e"),
            QStringLiteral("#38bdf8"),
            QStringLiteral("#f472b6"),
            QStringLiteral("#ef4444"),
            QStringLiteral("#2563eb"),
        };
        for (const QString& hex : presetHexes_) {
            auto* sw = new QToolButton(this);
            sw->setFixedSize(22, 22);
            sw->setCheckable(true);
            sw->setProperty("annotHex", hex);
            sw->setToolTip(hex.toUpper());
            connect(sw, &QToolButton::clicked, this, [this, hex]() {
                applyStyleToSelected(QColor(hex), 0.0, 0.0, true, false, false);
            });
            styleRow->addWidget(sw);
            styleColorBtns_.append(sw);
        }
        styleCustomColorBtn_ = new QToolButton(this);
        styleCustomColorBtn_->setText(QStringLiteral("+"));
        styleCustomColorBtn_->setFixedSize(22, 22);
        styleCustomColorBtn_->setToolTip(trKo("사용자 색상 선택..."));
        connect(styleCustomColorBtn_, &QToolButton::clicked, this, [this]() {
            const PdfAnnot* a = selectedAnnot();
            const QColor init = (a && a->color.isValid()) ? a->color : QColor(QStringLiteral("#ef4444"));
            const QColor picked = QColorDialog::getColor(init, this, trKo("주석 색상 선택"));
            if (picked.isValid()) applyStyleToSelected(picked, 0.0, 0.0, true, false, false);
        });
        styleRow->addWidget(styleCustomColorBtn_);
        styleRow->addSpacing(8);
        styleWidthLabel_ = new QLabel(trKo("두께"), this);
        styleWidthLabel_->setObjectName(QStringLiteral("annotSliderLabel"));
        styleRow->addWidget(styleWidthLabel_);
        styleWidthSlider_ = new QSlider(Qt::Horizontal, this);
        styleWidthSlider_->setRange(1, 24);
        styleWidthSlider_->setSingleStep(1);
        styleWidthSlider_->setPageStep(2);
        styleWidthSlider_->setValue(4);
        styleWidthSlider_->setFixedWidth(96);
        styleWidthSlider_->setToolTip(trKo("선 두께 조절 (0.5~12pt)"));
        styleWidthSlider_->setCursor(Qt::PointingHandCursor);
        styleRow->addWidget(styleWidthSlider_);
        styleWidthValueLabel_ = new QLabel(QStringLiteral("2pt"), this);
        styleWidthValueLabel_->setObjectName(QStringLiteral("annotSliderValue"));
        styleWidthValueLabel_->setFixedWidth(36);
        styleWidthValueLabel_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        styleRow->addWidget(styleWidthValueLabel_);
        connect(styleWidthSlider_, &QSlider::valueChanged, this, [this](int val) {
            if (styleWidthValueLabel_) {
                const double pt = val * 0.5;
                styleWidthValueLabel_->setText(
                    (val % 2 == 0) ? QStringLiteral("%1pt").arg(val / 2)
                                   : QStringLiteral("%1pt").arg(pt, 0, 'f', 1));
            }
            if (styleWidthSlider_->isSliderDown()) return;
            if (val != styleWidthCommitted_) {
                styleWidthCommitted_ = val;
                applyStyleToSelected(QColor(), val * 0.5, 0.0, false, true, false);
            }
        });
        connect(styleWidthSlider_, &QSlider::sliderReleased, this, [this]() {
            const int val = styleWidthSlider_->value();
            if (val != styleWidthCommitted_) {
                styleWidthCommitted_ = val;
                applyStyleToSelected(QColor(), val * 0.5, 0.0, false, true, false);
            }
        });

        styleRow->addSpacing(8);
        styleOpacityLabel_ = new QLabel(trKo("투명도"), this);
        styleOpacityLabel_->setObjectName(QStringLiteral("annotSliderLabel"));
        styleRow->addWidget(styleOpacityLabel_);
        styleOpacitySlider_ = new QSlider(Qt::Horizontal, this);
        styleOpacitySlider_->setRange(10, 100);
        styleOpacitySlider_->setSingleStep(5);
        styleOpacitySlider_->setPageStep(10);
        styleOpacitySlider_->setValue(100);
        styleOpacitySlider_->setFixedWidth(96);
        styleOpacitySlider_->setToolTip(trKo("투명도 조절 (10~100%)"));
        styleOpacitySlider_->setCursor(Qt::PointingHandCursor);
        styleRow->addWidget(styleOpacitySlider_);
        styleOpacityValueLabel_ = new QLabel(QStringLiteral("100%"), this);
        styleOpacityValueLabel_->setObjectName(QStringLiteral("annotSliderValue"));
        styleOpacityValueLabel_->setFixedWidth(36);
        styleOpacityValueLabel_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        styleRow->addWidget(styleOpacityValueLabel_);
        connect(styleOpacitySlider_, &QSlider::valueChanged, this, [this](int val) {
            if (styleOpacityValueLabel_) {
                styleOpacityValueLabel_->setText(QStringLiteral("%1%").arg(val));
            }
            if (styleOpacitySlider_->isSliderDown()) return;
            if (val != styleOpacityCommitted_) {
                styleOpacityCommitted_ = val;
                applyStyleToSelected(QColor(), 0.0, val / 100.0, false, false, true);
            }
        });
        connect(styleOpacitySlider_, &QSlider::sliderReleased, this, [this]() {
            const int val = styleOpacitySlider_->value();
            if (val != styleOpacityCommitted_) {
                styleOpacityCommitted_ = val;
                applyStyleToSelected(QColor(), 0.0, val / 100.0, false, false, true);
            }
        });
        styleRow->addStretch(1);
        layout->addLayout(styleRow);

        auto* actions = new QHBoxLayout();
        actions->setSpacing(6);
        addBtn_ = new QPushButton(trKo("주석 추가"), this);
        addMenu_ = new QMenu(addBtn_);
        addNoteAct_ = addMenu_->addAction(trKo("메모 추가..."));
        addMenu_->addSeparator();
        addRectAct_ = addMenu_->addAction(trKo("사각형 주석"));
        addArrowAct_ = addMenu_->addAction(trKo("화살표 주석"));
        addInkAct_ = addMenu_->addAction(trKo("자유 필기 (잉크)"));
        addBtn_->setMenu(addMenu_);
        goBtn_ = new QPushButton(trKo("이동"), this);
        editBtn_ = new QPushButton(trKo("내용 수정..."), this);
        deleteBtn_ = new QPushButton(trKo("주석 삭제"), this);
        undoBtn_ = new QPushButton(trKo("실행 취소"), this);
        redoBtn_ = new QPushButton(trKo("다시 실행"), this);
        saveBtn_ = new QPushButton(trKo("저장"), this);
        exportBtn_ = new QPushButton(trKo("요약 내보내기..."), this);
        closeBtn_ = new QPushButton(trKo("닫기"), this);
        for (auto* b : {addBtn_, goBtn_, editBtn_, deleteBtn_, undoBtn_, redoBtn_, saveBtn_, exportBtn_, closeBtn_}) {
            b->setAutoDefault(false);
        }
        actions->addWidget(addBtn_);
        actions->addWidget(goBtn_);
        actions->addWidget(editBtn_);
        actions->addWidget(deleteBtn_);
        actions->addStretch(1);
        actions->addWidget(undoBtn_);
        actions->addWidget(redoBtn_);
        actions->addWidget(saveBtn_);
        actions->addWidget(exportBtn_);
        actions->addWidget(closeBtn_);
        layout->addLayout(actions);

        auto* delShortcut = new QAction(table_);
        delShortcut->setShortcut(QKeySequence::Delete);
        delShortcut->setShortcutContext(Qt::WidgetShortcut);
        table_->addAction(delShortcut);

        loadTimer_ = new QTimer(this);
        loadTimer_->setSingleShot(true);
        connect(loadTimer_, &QTimer::timeout, this, [this]() { loadNextChunk(); });

        connect(searchEdit_, &QLineEdit::textChanged, this, [this]() { applyFilter(); });
        connect(kindFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() { applyFilter(); });
        connect(refreshBtn_, &QPushButton::clicked, this, [this]() { refresh(); });
        connect(table_, &QTreeWidget::itemSelectionChanged, this, [this]() { onSelectionChanged(); });
        connect(table_, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem*, int) { jumpSelected(); });
        connect(table_, &QTreeWidget::customContextMenuRequested, this, [this](const QPoint& pos) { showContextMenu(pos); });
        connect(delShortcut, &QAction::triggered, this, [this]() { deleteSelected(); });
        connect(addNoteAct_, &QAction::triggered, this, [this]() { addNoteInteractive(); });
        connect(addRectAct_, &QAction::triggered, this, [this]() { startDrawFromManager(QStringLiteral("rect")); });
        connect(addArrowAct_, &QAction::triggered, this, [this]() { startDrawFromManager(QStringLiteral("arrow")); });
        connect(addInkAct_, &QAction::triggered, this, [this]() { startDrawFromManager(QStringLiteral("ink")); });
        connect(goBtn_, &QPushButton::clicked, this, [this]() { jumpSelected(); });
        connect(editBtn_, &QPushButton::clicked, this, [this]() { editSelected(); });
        connect(deleteBtn_, &QPushButton::clicked, this, [this]() { deleteSelected(); });
        connect(undoBtn_, &QPushButton::clicked, this, [this]() {
            if (cb_.onUndo) cb_.onUndo();
            syncExternalState();
        });
        connect(redoBtn_, &QPushButton::clicked, this, [this]() {
            if (cb_.onRedo) cb_.onRedo();
            syncExternalState();
        });
        connect(saveBtn_, &QPushButton::clicked, this, [this]() {
            if (cb_.onSave && cb_.onSave()) {
                refresh();
            } else {
                updateActions();
            }
        });
        connect(exportBtn_, &QPushButton::clicked, this, [this]() {
            if (cb_.onExportSummary) cb_.onExportSummary();
        });
        connect(closeBtn_, &QPushButton::clicked, this, [this]() { close(); });

        applyTheme(darkTheme_);
        updateTitle();
        updateActions();
    }

    ~AnnotationManagerDialog() override {
        loadGen_->fetch_add(1, std::memory_order_relaxed);
        chunkInFlight_ = false;
        if (loadTimer_) loadTimer_->stop();
    }

    void applyTheme(bool dark) {
        darkTheme_ = dark;
        applyWindowDarkTitleBar(this, dark);
        const QColor ic = dark ? QColor(QStringLiteral("#ececec")) : QColor(QStringLiteral("#2b2b2b"));
        addBtn_->setIcon(fluentIcon(QStringLiteral("plus"), ic, 16));
        addNoteAct_->setIcon(fluentIcon(QStringLiteral("notes"), ic, 16));
        addRectAct_->setIcon(fluentIcon(QStringLiteral("rectangle"), ic, 16));
        addArrowAct_->setIcon(fluentIcon(QStringLiteral("arrow"), ic, 16));
        addInkAct_->setIcon(fluentIcon(QStringLiteral("ink"), ic, 16));
        goBtn_->setIcon(fluentIcon(QStringLiteral("external"), ic, 16));
        editBtn_->setIcon(fluentIcon(QStringLiteral("edit_text"), ic, 16));
        deleteBtn_->setIcon(fluentIcon(QStringLiteral("delete"), dark ? QColor("#ff99a4") : QColor("#c42b1c"), 16));
        undoBtn_->setIcon(fluentIcon(QStringLiteral("undo"), ic, 16));
        redoBtn_->setIcon(fluentIcon(QStringLiteral("redo"), ic, 16));
        saveBtn_->setIcon(fluentIcon(QStringLiteral("save"), ic, 16));
        exportBtn_->setIcon(fluentIcon(QStringLiteral("download"), ic, 16));
        closeBtn_->setIcon(fluentIcon(QStringLiteral("close"), ic, 16));

        if (dark) {
            setStyleSheet(QStringLiteral(
                "QDialog#annotationManager { background: #1e1e1e; color: #f2f2f2; }"
                "QTreeWidget#annotationTable, QTextEdit#annotationDetails {"
                "  background: #252526; color: #f2f2f2; border: 1px solid #3c3c3c; border-radius: 4px; }"
                "QTreeWidget#annotationTable::item:alternate { background: #2a2a2d; }"
                "QTreeWidget#annotationTable::item:selected { background: #1e3a5f; color: #ffffff; }"
                "QHeaderView::section { background: #2d2d30; color: #e0e0e0; border: 0; border-right: 1px solid #3c3c3c; border-bottom: 1px solid #3c3c3c; padding: 4px 6px; }"
                "QLabel { color: #d4d4d4; }"
            ));
        } else {
            setStyleSheet(QStringLiteral(
                "QDialog#annotationManager { background: #f8f9fa; color: #1f1f1f; }"
                "QTreeWidget#annotationTable, QTextEdit#annotationDetails {"
                "  background: #ffffff; color: #1f1f1f; border: 1px solid #d9d9d9; border-radius: 4px; }"
                "QTreeWidget#annotationTable::item:alternate { background: #f6f8fa; }"
                "QTreeWidget#annotationTable::item:selected { background: #dcecf9; color: #1f1f1f; }"
                "QHeaderView::section { background: #f2f4f7; color: #1f1f1f; border: 0; border-right: 1px solid #e2e5ea; border-bottom: 1px solid #d9d9d9; padding: 4px 6px; }"
                "QLabel { color: #495057; }"
            ));
        }
    }

    void refresh() {
        loadGen_->fetch_add(1, std::memory_order_relaxed);
        chunkInFlight_ = false;
        loadTimer_->stop();
        if (const PdfAnnot* cur = selectedAnnot()) {
            savedKeyPage_ = cur->pageIndex;
            savedKeyXref_ = cur->xref;
        }
        items_.clear();
        table_->setSortingEnabled(false);
        table_->clear();
        pdfPath_ = cb_.pdfPath ? cb_.pdfPath() : QString();
        pageCount_ = cb_.pageCount ? cb_.pageCount() : 0;
        isHwpxMode_ = cb_.isHwpx && cb_.isHwpx();
        nextPage_ = 0;
        updateTitle();
        onSelectionChanged();
        updateCount();
        if (isVisible()) {
            if (isHwpxMode_ && cb_.loadHwpxMemos) {
                loadHwpxMemosAsync();
            } else if (!pdfPath_.isEmpty() && pageCount_ > 0) {
                loadTimer_->start(0);
            }
        }
    }

    void syncExternalState() {
        const QString curPdf = cb_.pdfPath ? cb_.pdfPath() : QString();
        const int curPages = cb_.pageCount ? cb_.pageCount() : 0;
        if (isVisible() && (curPdf != pdfPath_ || curPages != pageCount_)) {
            refresh();
            return;
        }
        updateTitle();
        updateActions();
    }

protected:
    void showEvent(QShowEvent* event) override {
        QDialog::showEvent(event);
        refresh();
    }

    void hideEvent(QHideEvent* event) override {
        loadGen_->fetch_add(1, std::memory_order_relaxed);
        chunkInFlight_ = false;
        loadTimer_->stop();
        if (cb_.onClosed) cb_.onClosed();
        QDialog::hideEvent(event);
    }

private:
    static QString kindLabel(const QString& type) {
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

    static bool isEditableCommentType(const QString& type) {
        return type == QLatin1String("note") ||
               type == QLatin1String("highlight") ||
               type == QLatin1String("underline") ||
               type == QLatin1String("strikeout") ||
               type == QLatin1String("squiggly") ||
               type == QLatin1String("square") ||
               type == QLatin1String("circle") ||
               type == QLatin1String("line") ||
               type == QLatin1String("ink");
    }

    void updateTitle() {
        const QString disp = cb_.displayPath ? cb_.displayPath() : pdfPath_;
        const QString name = QFileInfo(disp).fileName();
        setWindowTitle(name.isEmpty()
                           ? trKo("주석 관리")
                           : (trKo("주석 관리") + QStringLiteral(" — ") + name));
    }

    bool matchesFilter(const PdfAnnot& a) const {
        const QString kind = kindFilter_->currentData().toString();
        if (kind == QLatin1String("other")) {
            if (a.type == QLatin1String("note") ||
                a.type == QLatin1String("highlight") ||
                a.type == QLatin1String("square") ||
                a.type == QLatin1String("line") ||
                a.type == QLatin1String("ink")) {
                return false;
            }
        } else if (kind != QLatin1String("all") && a.type != kind) {
            return false;
        }
        const QString q = searchEdit_->text().trimmed();
        if (q.isEmpty()) return true;
        const QString haystack = QString::number(a.pageIndex + 1) + QLatin1Char(' ') +
                                 kindLabel(a.type) + QLatin1Char(' ') +
                                 a.contents + QLatin1Char(' ') +
                                 a.quote + QLatin1Char(' ') +
                                 a.author;
        return haystack.contains(q, Qt::CaseInsensitive);
    }

    void addAnnotationRow(const PdfAnnot& a) {
        const int idx = static_cast<int>(items_.size());
        items_.append(a);
        QString preview = a.contents.trimmed().isEmpty() ? a.quote.trimmed() : a.contents.trimmed();
        if (preview.isEmpty()) preview = trKo("(내용 없음)");
        const QString oneLine = preview.simplified().left(160);
        auto* row = new AnnotationTreeItem({
            a.pageIndex < 0 ? (a.quote.isEmpty() ? trKo("메모 #%1").arg(a.xref) : a.quote)
                            : QString::number(a.pageIndex + 1),
            kindLabel(a.type),
            oneLine,
            a.author,
        });
        row->setData(0, Qt::UserRole, idx);
        row->setData(0, Qt::UserRole + 1, a.pageIndex);
        row->setData(0, Qt::UserRole + 2, a.xref);
        row->setToolTip(2, preview.left(2000));
        table_->addTopLevelItem(row);
        const bool visible = matchesFilter(a);
        row->setHidden(!visible);
        if (visible && a.pageIndex == savedKeyPage_ && a.xref == savedKeyXref_ && savedKeyXref_ > 0) {
            table_->setCurrentItem(row);
        }
    }

    void loadHwpxMemosAsync() {
        if (!isVisible() || !cb_.loadHwpxMemos || chunkInFlight_) return;
        const auto token = loadGen_;
        const int gen = token->load(std::memory_order_relaxed);
        auto loader = cb_.loadHwpxMemos;
        chunkInFlight_ = true;
        QPointer<AnnotationManagerDialog> self(this);
        QThreadPool::globalInstance()->start([self, token, gen, loader]() {
            QString err;
            QVector<PdfAnnot> batch = loader(&err);
            if (token->load(std::memory_order_relaxed) != gen || !qApp) return;
            QMetaObject::invokeMethod(qApp, [self, token, gen, batch = std::move(batch)]() {
                if (!self || token->load(std::memory_order_relaxed) != gen) return;
                self->chunkInFlight_ = false;
                for (const PdfAnnot& a : batch) {
                    self->addAnnotationRow(a);
                }
                self->table_->setSortingEnabled(true);
                self->table_->sortItems(0, Qt::AscendingOrder);
                self->updateCount();
                self->onSelectionChanged();
            }, Qt::QueuedConnection);
        });
    }

    void loadNextChunk() {
        if (!isVisible() || pdfPath_.isEmpty() || nextPage_ >= pageCount_ || chunkInFlight_) return;
        constexpr int kChunkPages = 4;
        const int startPage = nextPage_;
        const int endPage = qMin(pageCount_, nextPage_ + kChunkPages);
        const QString path = pdfPath_;
        const auto token = loadGen_;
        const int gen = token->load(std::memory_order_relaxed);
        chunkInFlight_ = true;
        QPointer<AnnotationManagerDialog> self(this);
        QThreadPool::globalInstance()->start([self, path, startPage, endPage, token, gen]() {
            QVector<PdfAnnot> batch;
            for (int p = startPage; p < endPage; ++p) {
                if (token->load(std::memory_order_relaxed) != gen) return;
                const QVector<PdfAnnot> pageAnnots = PdfBridge::instance().pageAnnots(path, p);
                batch.append(pageAnnots);
            }
            if (token->load(std::memory_order_relaxed) != gen || !qApp) return;
            QMetaObject::invokeMethod(qApp, [self, token, gen, endPage, batch = std::move(batch)]() {
                if (!self || token->load(std::memory_order_relaxed) != gen) return;
                self->chunkInFlight_ = false;
                for (const PdfAnnot& a : batch) {
                    self->addAnnotationRow(a);
                }
                self->nextPage_ = endPage;
                if (self->nextPage_ < self->pageCount_) {
                    self->updateCount();
                    self->loadTimer_->start(1);
                } else {
                    self->table_->setSortingEnabled(true);
                    self->table_->sortItems(0, Qt::AscendingOrder);
                    self->updateCount();
                    self->onSelectionChanged();
                }
            }, Qt::QueuedConnection);
        });
    }

    void applyFilter() {
        for (int i = 0; i < table_->topLevelItemCount(); ++i) {
            auto* item = table_->topLevelItem(i);
            const int idx = item->data(0, Qt::UserRole).toInt();
            const bool ok = (idx >= 0 && idx < items_.size()) && matchesFilter(items_[idx]);
            item->setHidden(!ok);
        }
        onSelectionChanged();
        updateCount();
    }

    void updateCount() {
        const int total = table_->topLevelItemCount();
        int visible = 0;
        for (int i = 0; i < total; ++i) {
            if (!table_->topLevelItem(i)->isHidden()) ++visible;
        }
        QString text = trKo("%1 / %2개 주석").arg(visible).arg(total);
        if (!isHwpxMode_ && !pdfPath_.isEmpty() && nextPage_ < pageCount_) {
            text += trKo(" · 페이지 읽는 중 (%1 / %2)...").arg(nextPage_ + 1).arg(pageCount_);
        }
        countLabel_->setText(text);
    }

    const PdfAnnot* selectedAnnot() const {
        auto* item = table_->currentItem();
        if (!item || item->isHidden()) return nullptr;
        const int idx = item->data(0, Qt::UserRole).toInt();
        if (idx < 0 || idx >= items_.size()) return nullptr;
        return &items_[idx];
    }

    void updateActions() {
        const PdfAnnot* a = selectedAnnot();
        const State st = cb_.state ? cb_.state() : State{};
        const bool canJumpHwpx = isHwpxMode_ && a != nullptr && cb_.onJumpText &&
                                 !a->quote.trimmed().isEmpty() &&
                                 !a->quote.trimmed().endsWith(QStringLiteral(".xml"), Qt::CaseInsensitive);
        addBtn_->setEnabled(!isHwpxMode_ && st.editable && pageCount_ > 0);
        goBtn_->setEnabled(a != nullptr && (a->pageIndex >= 0 || canJumpHwpx));
        editBtn_->setEnabled(st.editable && a != nullptr && a->xref > 0 && isEditableCommentType(a->type));
        deleteBtn_->setEnabled(st.editable && a != nullptr && a->xref > 0);
        undoBtn_->setEnabled(!isHwpxMode_ && st.editable && st.canUndo);
        redoBtn_->setEnabled(!isHwpxMode_ && st.editable && st.canRedo);
        saveBtn_->setEnabled(!isHwpxMode_ && st.editable && st.canSave);
        exportBtn_->setEnabled(!isHwpxMode_ && cb_.onExportSummary != nullptr);

        const bool styleOk = !isHwpxMode_ && st.editable && a != nullptr && a->xref > 0;
        const bool hasStroke = a != nullptr && (a->type == QLatin1String("square") ||
                                                a->type == QLatin1String("circle") ||
                                                a->type == QLatin1String("line") ||
                                                a->type == QLatin1String("ink") ||
                                                a->type == QLatin1String("freetext"));
        const QString curHex = (a && a->color.isValid()) ? a->color.name().toLower() : QString();
        auto makeSw = [&](const QColor& col, bool sel) {
            QPixmap pm(32, 32);
            pm.fill(Qt::transparent);
            pm.setDevicePixelRatio(2.0);
            QPainter p(&pm);
            p.setRenderHint(QPainter::Antialiasing, true);
            if (sel) {
                p.setPen(QPen(darkTheme_ ? QColor("#60b4ff") : QColor("#0f6cbd"), 1.6));
                p.setBrush(Qt::NoBrush);
                p.drawEllipse(QRectF(1.2, 1.2, 13.6, 13.6));
            }
            p.setPen(QPen(darkTheme_ ? QColor(255, 255, 255, 55) : QColor(0, 0, 0, 45), 0.8));
            p.setBrush(col);
            p.drawEllipse(QRectF(3.0, 3.0, 10.0, 10.0));
            p.end();
            return QIcon(pm);
        };
        if (styleLabel_) styleLabel_->setEnabled(styleOk);
        for (QToolButton* sw : styleColorBtns_) {
            const QString hex = sw->property("annotHex").toString().toLower();
            const bool sel = styleOk && (hex == curHex);
            sw->setEnabled(styleOk);
            sw->blockSignals(true);
            sw->setChecked(sel);
            sw->setIcon(makeSw(QColor(hex), sel));
            sw->blockSignals(false);
        }
        if (styleCustomColorBtn_) styleCustomColorBtn_->setEnabled(styleOk);
        const bool showWidth = (!a || hasStroke);
        if (styleWidthLabel_) {
            styleWidthLabel_->setVisible(showWidth);
            styleWidthLabel_->setEnabled(styleOk && hasStroke);
        }
        if (styleWidthValueLabel_) {
            styleWidthValueLabel_->setVisible(showWidth);
            styleWidthValueLabel_->setEnabled(styleOk && hasStroke);
        }
        if (styleWidthSlider_) {
            styleWidthSlider_->setVisible(showWidth);
            styleWidthSlider_->setEnabled(styleOk && hasStroke);
            if (!styleWidthSlider_->isSliderDown()) {
                const double wPt = (a && a->borderWidth > 0.0f) ? static_cast<double>(a->borderWidth) : 2.0;
                const int halfPt = std::clamp(qRound(wPt * 2.0), 1, 24);
                styleWidthCommitted_ = halfPt;
                styleWidthSlider_->blockSignals(true);
                styleWidthSlider_->setValue(halfPt);
                styleWidthSlider_->blockSignals(false);
                if (styleWidthValueLabel_) {
                    styleWidthValueLabel_->setText(
                        (halfPt % 2 == 0) ? QStringLiteral("%1pt").arg(halfPt / 2)
                                          : QStringLiteral("%1pt").arg(halfPt * 0.5, 0, 'f', 1));
                }
            }
        }
        if (styleOpacityLabel_) styleOpacityLabel_->setEnabled(styleOk);
        if (styleOpacityValueLabel_) styleOpacityValueLabel_->setEnabled(styleOk);
        if (styleOpacitySlider_) {
            styleOpacitySlider_->setEnabled(styleOk);
            if (!styleOpacitySlider_->isSliderDown()) {
                const double op = (a && a->opacity > 0.0f) ? static_cast<double>(a->opacity) : 1.0;
                const int pct = std::clamp(qRound(op * 100.0), 10, 100);
                styleOpacityCommitted_ = pct;
                styleOpacitySlider_->blockSignals(true);
                styleOpacitySlider_->setValue(pct);
                styleOpacitySlider_->blockSignals(false);
                if (styleOpacityValueLabel_) {
                    styleOpacityValueLabel_->setText(QStringLiteral("%1%").arg(pct));
                }
            }
        }
    }

    void applyStyleToSelected(const QColor& col, double widthPt, double opacity,
                              bool changeCol, bool changeWidth, bool changeOpacity) {
        const PdfAnnot* a = selectedAnnot();
        if (!a || isHwpxMode_ || !cb_.onEdit || a->pageIndex < 0) return;
        const bool hasStroke = (a->type == QLatin1String("square") || a->type == QLatin1String("circle") ||
                                a->type == QLatin1String("line") || a->type == QLatin1String("ink") ||
                                a->type == QLatin1String("freetext"));
        QJsonObject op{
            {QStringLiteral("action"), QStringLiteral("update_annot_style")},
            {QStringLiteral("page"), a->pageIndex},
            {QStringLiteral("nm"), a->nm},
            {QStringLiteral("xref"), a->xref},
            {QStringLiteral("annot_type"), a->type},
            {QStringLiteral("rect"), QJsonArray{a->rect.left(), a->rect.top(), a->rect.right(), a->rect.bottom()}},
        };
        if (changeCol && col.isValid()) {
            op.insert(QStringLiteral("color"), QJsonArray{col.redF(), col.greenF(), col.blueF()});
        }
        if (changeWidth && hasStroke) {
            op.insert(QStringLiteral("width"), std::clamp(widthPt, 0.5, 24.0));
        }
        if (changeOpacity) {
            op.insert(QStringLiteral("opacity"), std::clamp(opacity, 0.05, 1.0));
        }
        savedKeyPage_ = a->pageIndex;
        savedKeyXref_ = a->xref;
        cb_.onEdit(QJsonArray{op}, trKo("주석 스타일을 변경했습니다 (Ctrl+S로 저장)."));
        refresh();
    }

    void onSelectionChanged() {
        updateActions();
        const PdfAnnot* a = selectedAnnot();
        if (!a) {
            details_->clear();
            return;
        }
        QString text = a->contents;
        if (a->pageIndex >= 0 && !a->quote.trimmed().isEmpty()) {
            if (!text.isEmpty()) text += QStringLiteral("\n\n");
            text += trKo("하이라이트된 텍스트:") + QLatin1Char('\n') + a->quote;
        } else if (a->pageIndex < 0 && !a->quote.trimmed().isEmpty()) {
            if (!text.isEmpty()) text += QStringLiteral("\n\n");
            text += a->quote;
        }
        details_->setPlainText(text);
    }

    void jumpSelected() {
        if (const PdfAnnot* a = selectedAnnot()) {
            if (isHwpxMode_ && a->pageIndex < 0) {
                const QString target = a->quote.trimmed();
                if (cb_.onJumpText && !target.isEmpty() &&
                    !target.endsWith(QStringLiteral(".xml"), Qt::CaseInsensitive)) {
                    cb_.onJumpText(target);
                }
                return;
            }
            if (cb_.onJump) cb_.onJump(a->pageIndex, a->rect);
        }
    }

    void editSelected() {
        const PdfAnnot* a = selectedAnnot();
        if (!a || a->xref <= 0 || !editBtn_->isEnabled()) return;
        bool ok = false;
        const QString next = QInputDialog::getMultiLineText(
            this, trKo("주석 내용 수정"), trKo("내용"), a->contents, &ok);
        if (!ok || next == a->contents) return;
        savedKeyPage_ = a->pageIndex;
        savedKeyXref_ = a->xref;
        if (isHwpxMode_) {
            if (cb_.onEditHwpxMemo && cb_.onEditHwpxMemo(a->xref - 1, next)) {
                refresh();
            }
            return;
        }
        QJsonArray ops;
        ops.append(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("edit_note")},
            {QStringLiteral("page"), a->pageIndex},
            {QStringLiteral("xref"), a->xref},
            {QStringLiteral("nm"), a->nm},
            {QStringLiteral("annot_type"), a->type},
            {QStringLiteral("rect"), QJsonArray{a->rect.left(), a->rect.top(),
                                                a->rect.right(), a->rect.bottom()}},
            {QStringLiteral("text"), next},
        });
        if (cb_.onEdit) {
            cb_.onEdit(ops, trKo("주석 내용을 수정했습니다."));
        }
        refresh();
    }

    void deleteSelected() {
        const PdfAnnot* a = selectedAnnot();
        if (!a || a->xref <= 0 || !deleteBtn_->isEnabled()) return;
        if (QMessageBox::question(
                this, trKo("주석 삭제"),
                trKo("선택한 주석을 삭제할까요?")) != QMessageBox::Yes) {
            return;
        }
        if (isHwpxMode_) {
            if (cb_.onDeleteHwpxMemo && cb_.onDeleteHwpxMemo(a->xref - 1)) {
                refresh();
            }
            return;
        }
        QJsonArray ops;
        ops.append(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("delete_annot")},
            {QStringLiteral("page"), a->pageIndex},
            {QStringLiteral("xref"), a->xref},
            {QStringLiteral("nm"), a->nm},
            {QStringLiteral("annot_type"), a->type},
            {QStringLiteral("rect"), QJsonArray{a->rect.left(), a->rect.top(),
                                                a->rect.right(), a->rect.bottom()}},
        });
        if (cb_.onEdit) {
            cb_.onEdit(ops, trKo("주석을 삭제했습니다."));
        }
        refresh();
    }

    void addNoteInteractive() {
        const State st = cb_.state ? cb_.state() : State{};
        if (isHwpxMode_ || !st.editable || pageCount_ <= 0) return;

        int defaultPage = cb_.currentPage ? cb_.currentPage() : 0;
        if (const PdfAnnot* sel = selectedAnnot(); sel && sel->pageIndex >= 0) {
            defaultPage = sel->pageIndex;
        }
        defaultPage = qBound(0, defaultPage, pageCount_ - 1);

        QDialog dlg(this);
        dlg.setWindowTitle(trKo("메모 추가"));
        dlg.resize(420, 260);
        applyWindowDarkTitleBar(&dlg, darkTheme_);
        if (darkTheme_) {
            dlg.setStyleSheet(QStringLiteral(
                "QDialog { background: #1e1e1e; color: #f2f2f2; }"
                "QLabel { color: #d4d4d4; }"
                "QTextEdit, QSpinBox { background: #252526; color: #f2f2f2; border: 1px solid #3c3c3c; border-radius: 4px; }"
            ));
        }
        auto* v = new QVBoxLayout(&dlg);
        auto* form = new QFormLayout();
        auto* pageSpin = new QSpinBox(&dlg);
        pageSpin->setRange(1, pageCount_);
        pageSpin->setValue(defaultPage + 1);
        form->addRow(trKo("페이지:"), pageSpin);
        v->addLayout(form);

        v->addWidget(new QLabel(trKo("메모 내용"), &dlg));
        auto* textEdit = new QTextEdit(&dlg);
        textEdit->setPlaceholderText(trKo("메모 내용을 입력하세요"));
        textEdit->setFocus();
        v->addWidget(textEdit, 1);

        auto* box = new QDialogButtonBox(&dlg);
        auto* okBtn = box->addButton(trKo("추가"), QDialogButtonBox::AcceptRole);
        auto* cancelBtn = box->addButton(trKo("취소"), QDialogButtonBox::RejectRole);
        okBtn->setDefault(true);
        connect(okBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
        connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);
        v->addWidget(box);

        if (dlg.exec() != QDialog::Accepted) return;
        const QString text = textEdit->toPlainText().trimmed();
        if (text.isEmpty()) return;

        const int targetPage = qBound(0, pageSpin->value() - 1, pageCount_ - 1);
        int samePageNotes = 0;
        for (const PdfAnnot& it : items_) {
            if (it.pageIndex == targetPage && it.type == QLatin1String("note")) {
                ++samePageNotes;
            }
        }
        const double x = 48.0 + ((samePageNotes / 10) % 4) * 36.0;
        const double y = 48.0 + (samePageNotes % 10) * 32.0;

        QJsonArray ops;
        ops.append(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("note")},
            {QStringLiteral("page"), targetPage},
            {QStringLiteral("x"), x},
            {QStringLiteral("y"), y},
            {QStringLiteral("text"), text},
        });
        if (cb_.onEdit) {
            cb_.onEdit(ops, trKo("메모를 추가했습니다 (Ctrl+S로 저장)."));
        }
        refresh();
    }

    void startDrawFromManager(const QString& kind) {
        const State st = cb_.state ? cb_.state() : State{};
        if (isHwpxMode_ || !st.editable || pageCount_ <= 0) return;
        if (cb_.onStartDraw) cb_.onStartDraw(kind);
    }

    void showContextMenu(const QPoint& pos) {
        auto* item = table_->itemAt(pos);
        QMenu menu(this);
        if (addBtn_->isEnabled()) {
            auto* addNoteAct = menu.addAction(addNoteAct_->icon(), addNoteAct_->text());
            connect(addNoteAct, &QAction::triggered, this, [this]() { addNoteInteractive(); });
            if (item) menu.addSeparator();
        }
        if (item) {
            table_->setCurrentItem(item);
            auto* goAct = menu.addAction(goBtn_->icon(), goBtn_->text());
            goAct->setEnabled(goBtn_->isEnabled());
            connect(goAct, &QAction::triggered, this, [this]() { jumpSelected(); });

            auto* editAct = menu.addAction(editBtn_->icon(), editBtn_->text());
            editAct->setEnabled(editBtn_->isEnabled());
            connect(editAct, &QAction::triggered, this, [this]() { editSelected(); });

            auto* delAct = menu.addAction(deleteBtn_->icon(), deleteBtn_->text());
            delAct->setEnabled(deleteBtn_->isEnabled());
            connect(delAct, &QAction::triggered, this, [this]() { deleteSelected(); });
        }
        if (menu.isEmpty()) return;
        menu.exec(table_->viewport()->mapToGlobal(pos));
    }

    Callbacks cb_;
    bool darkTheme_ = false;
    bool isHwpxMode_ = false;
    QString pdfPath_;
    int pageCount_ = 0;
    int nextPage_ = 0;
    int savedKeyPage_ = -1;
    int savedKeyXref_ = -1;
    QVector<PdfAnnot> items_;
    QLineEdit* searchEdit_ = nullptr;
    QComboBox* kindFilter_ = nullptr;
    QPushButton* refreshBtn_ = nullptr;
    QTreeWidget* table_ = nullptr;
    QTextEdit* details_ = nullptr;
    QLabel* countLabel_ = nullptr;
    QPushButton* addBtn_ = nullptr;
    QMenu* addMenu_ = nullptr;
    QAction* addNoteAct_ = nullptr;
    QAction* addRectAct_ = nullptr;
    QAction* addArrowAct_ = nullptr;
    QAction* addInkAct_ = nullptr;
    QPushButton* goBtn_ = nullptr;
    QPushButton* editBtn_ = nullptr;
    QPushButton* deleteBtn_ = nullptr;
    QPushButton* undoBtn_ = nullptr;
    QPushButton* redoBtn_ = nullptr;
    QPushButton* saveBtn_ = nullptr;
    QPushButton* exportBtn_ = nullptr;
    QPushButton* closeBtn_ = nullptr;
    QLabel* styleLabel_ = nullptr;
    QStringList presetHexes_;
    QVector<QToolButton*> styleColorBtns_;
    QToolButton* styleCustomColorBtn_ = nullptr;
    QLabel* styleWidthLabel_ = nullptr;
    QSlider* styleWidthSlider_ = nullptr;
    QLabel* styleWidthValueLabel_ = nullptr;
    QLabel* styleOpacityLabel_ = nullptr;
    QSlider* styleOpacitySlider_ = nullptr;
    QLabel* styleOpacityValueLabel_ = nullptr;
    int styleWidthCommitted_ = 4;
    int styleOpacityCommitted_ = 100;
    QTimer* loadTimer_ = nullptr;
    std::shared_ptr<std::atomic<int>> loadGen_ = std::make_shared<std::atomic<int>>(0);
    bool chunkInFlight_ = false;
};
