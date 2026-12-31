#include "native_editor.h"
#include "i18n.h"

#include "fluent_icons.h"
#include "fluent_theme.h"
#include "form_popup.h"
#include "main_window.h"
#include "page_organizer_dialog.h"
#include "pdf_tools_dialogs.h"
#include "raster_pool.h"
#include "signature_dialog.h"
#include "window_chrome.h"
#include "windows_save_dialog.h"

#include <QAbstractSpinBox>
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QCloseEvent>
#include <QColorDialog>
#include <QComboBox>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHash>
#include <QInputDialog>
#include <QIntValidator>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QPair>
#include <QProcess>
#include <QPushButton>
#include <QSaveFile>
#include <QShortcut>
#include <QShowEvent>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStatusBar>
#include <QStyle>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <limits>

namespace {

constexpr int kMaxSnapshots = 20;
constexpr double kMmToPt = 72.0 / 25.4;

QString editorRecoveryPathFor(const QString& pdfPath) {
    const QString local = qEnvironmentVariable("LOCALAPPDATA");
    const QString base = local.isEmpty()
                             ? QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
                             : (local + QStringLiteral("/sPDF"));
    const QString dir = base + QStringLiteral("/recovery");
    QDir().mkpath(dir);
    const QByteArray hash = QCryptographicHash::hash(
        QFileInfo(pdfPath).absoluteFilePath().toLower().toUtf8(),
        QCryptographicHash::Sha256).toHex();
    return dir + QLatin1Char('/') + QString::fromLatin1(hash) + QStringLiteral(".json");
}

void writeEditorRecovery(const QString& recoveryPath, const QString& pdfPath, const QJsonArray& ops) {
    if (recoveryPath.isEmpty()) return;
    if (ops.isEmpty()) {
        QFile::remove(recoveryPath);
        return;
    }
    QSaveFile out(recoveryPath);
    if (!out.open(QIODevice::WriteOnly)) return;
    const QJsonObject obj{
        {QStringLiteral("source"), QFileInfo(pdfPath).absoluteFilePath()},
        {QStringLiteral("operations"), ops},
    };
    out.write(QJsonDocument(obj).toJson(QJsonDocument::Compact));
    out.commit();
}

void styleSubDialog(QDialog& d, bool darkTheme, const QString& title, int minWidth = 360) {
    d.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    d.setWindowTitle(title);
    d.setMinimumWidth(minWidth);
    applyWindowDarkTitleBar(&d, darkTheme);
}

QDialogButtonBox* makeAccentButtons(QDialog& d, const QString& okText = trKo("적용")) {
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
    if (auto* okBtn = bb->button(QDialogButtonBox::Ok)) {
        okBtn->setText(okText);
        okBtn->setProperty("accent", true);
        okBtn->style()->unpolish(okBtn);
        okBtn->style()->polish(okBtn);
    }
    if (auto* cancelBtn = bb->button(QDialogButtonBox::Cancel)) {
        cancelBtn->setText(trKo("취소"));
    }
    QObject::connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    QObject::connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    return bb;
}

class PersistentEditorWorker {
public:
    ~PersistentEditorWorker() { stop(); }

    void stop() {
        if (!proc_) return;
        if (proc_->state() == QProcess::Running) {
            proc_->write("{\"cmd\":\"quit\"}\n");
            proc_->waitForBytesWritten(500);
            proc_->closeWriteChannel();
            if (!proc_->waitForFinished(1200)) {
                proc_->kill();
                proc_->waitForFinished(1000);
            }
        }
        proc_.reset();
        buffer_.clear();
    }

    bool request(
        QWidget* parent,
        const QJsonObject& rawReq,
        QJsonObject* replyOut,
        QString* errorOut,
        int timeoutMs = 120000) {
        QJsonObject req = rawReq;
        if (!req.contains(QStringLiteral("password"))) {
            const QString src = req.value(QStringLiteral("source")).toString();
            const QString pw = PdfBridge::instance().passwordFor(src);
            if (!pw.isEmpty()) req.insert(QStringLiteral("password"), pw);
        }
        const QString bundled = QCoreApplication::applicationDirPath() + QStringLiteral("/leaflet-editor.exe");
        if (!QFile::exists(bundled)) {
            return runEditorWorkerSync(parent, req, replyOut, errorOut, timeoutMs);
        }
        if (!ensureStarted(bundled, errorOut)) {
            return false;
        }
        QByteArray payload = QJsonDocument(req).toJson(QJsonDocument::Compact);
        payload.append('\n');
        if (proc_->write(payload) != payload.size()) {
            stop();
            if (errorOut) *errorOut = trKo("편집 작업 프로세스에 요청을 전달할 수 없습니다.");
            return false;
        }

        QEventLoop loop;
        QTimer timer;
        timer.setSingleShot(true);
        bool timedOut = false;
        bool procEnded = false;
        QByteArray responseLine;

        auto tryExtractLine = [&]() {
            const int nl = buffer_.indexOf('\n');
            if (nl >= 0) {
                responseLine = buffer_.left(nl).trimmed();
                buffer_.remove(0, nl + 1);
                loop.quit();
            }
        };

        const auto cRead = QObject::connect(proc_.get(), &QProcess::readyReadStandardOutput, &loop, [&]() {
            buffer_.append(proc_->readAllStandardOutput());
            tryExtractLine();
        });
        const auto cFin = QObject::connect(
            proc_.get(), qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            &loop, [&](int, QProcess::ExitStatus) {
                buffer_.append(proc_->readAllStandardOutput());
                procEnded = true;
                loop.quit();
            });
        const auto cErr = QObject::connect(&timer, &QTimer::timeout, &loop, [&]() {
            timedOut = true;
            loop.quit();
        });

        QApplication::setOverrideCursor(Qt::BusyCursor);
        timer.start(timeoutMs);
        tryExtractLine();
        if (responseLine.isEmpty() && !procEnded && !timedOut) {
            loop.exec(QEventLoop::ExcludeUserInputEvents);
        }
        timer.stop();
        QObject::disconnect(cRead);
        QObject::disconnect(cFin);
        QObject::disconnect(cErr);
        QApplication::restoreOverrideCursor();

        if (timedOut) {
            stop();
            if (errorOut) *errorOut = trKo("작업 시간이 초과되었습니다.");
            return false;
        }
        if (responseLine.isEmpty() && procEnded) {
            const int nl = buffer_.indexOf('\n');
            responseLine = (nl >= 0 ? buffer_.left(nl) : buffer_).trimmed();
            stop();
        }
        if (responseLine.isEmpty()) {
            stop();
            if (errorOut) *errorOut = trKo("편집 작업 프로세스에서 응답이 없습니다.");
            return false;
        }
        QJsonParseError pe{};
        const QJsonDocument doc = QJsonDocument::fromJson(responseLine, &pe);
        if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
            if (errorOut) *errorOut = trKo("잘못된 응답 형식입니다: %1").arg(pe.errorString());
            return false;
        }
        const QJsonObject reply = doc.object();
        if (replyOut) *replyOut = reply;
        if (reply.contains(QStringLiteral("error"))) {
            if (errorOut) *errorOut = reply.value(QStringLiteral("error")).toString();
            return false;
        }
        return true;
    }

private:
    bool ensureStarted(const QString& program, QString* errorOut) {
        if (proc_ && proc_->state() == QProcess::Running) {
            return true;
        }
        proc_ = std::make_unique<QProcess>();
        buffer_.clear();
        proc_->setProcessChannelMode(QProcess::SeparateChannels);
        proc_->start(program, {QStringLiteral("--daemon")});
        if (!proc_->waitForStarted(5000)) {
            proc_.reset();
            if (errorOut) *errorOut = trKo("편집 작업 프로세스를 시작할 수 없습니다.");
            return false;
        }
        return true;
    }

    std::unique_ptr<QProcess> proc_;
    QByteArray buffer_;
};

int targetPageFromOp(const QJsonObject& op) {
    if (op.contains(QStringLiteral("page")) && op.value(QStringLiteral("page")).isDouble()) {
        return op.value(QStringLiteral("page")).toInt(-1);
    }
    const QJsonArray pages = op.value(QStringLiteral("pages")).toArray();
    if (pages.size() == 1 && pages.at(0).isDouble()) {
        return pages.at(0).toInt(-1);
    }
    return -1;
}

void updateColorSwatchButton(QPushButton* btn, const QColor& color) {
    if (!btn) return;
    QPixmap pm(14, 14);
    pm.fill(color.isValid() ? color : QColor(Qt::transparent));
    QPainter p(&pm);
    p.setPen(QColor(0, 0, 0, 120));
    p.drawRect(0, 0, 13, 13);
    p.end();
    btn->setIcon(QIcon(pm));
    btn->setText(color.isValid() ? color.name().toUpper() : QString());
}

class BindingGuidePreviewWidget final : public QWidget {
public:
    explicit BindingGuidePreviewWidget(bool darkTheme, QWidget* parent = nullptr)
        : QWidget(parent), darkTheme_(darkTheme) {
        setFixedSize(220, 148);
    }

    void setParams(const QString& edge, double offsetMm, double insetMm, bool dashed, bool mirror) {
        edge_ = edge;
        offsetMm_ = std::max(0.0, offsetMm);
        insetMm_ = std::max(0.0, insetMm);
        dashed_ = dashed;
        mirror_ = mirror;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.fillRect(rect(), darkTheme_ ? QColor(0x1f, 0x1f, 0x1f) : QColor(0xeb, 0xee, 0xf2));
        p.setPen(QPen(darkTheme_ ? QColor(0x3a, 0x3a, 0x3a) : QColor(0xd0, 0xd4, 0xdc), 1.0));
        p.drawRoundedRect(rect().adjusted(0, 0, -1, -1), 6, 6);

        constexpr double kRefW = 210.0;
        constexpr double kRefH = 297.0;
        const auto drawOnePage = [&](const QRectF& pageRc, const QString& edgeName) {
            p.setPen(QPen(darkTheme_ ? QColor(0x55, 0x55, 0x55) : QColor(0xb8, 0xbd, 0xc7), 1.0));
            p.setBrush(Qt::white);
            p.drawRect(pageRc);
            QPen gp(QColor(0xe1, 0x1d, 0x48), 1.6, dashed_ ? Qt::DashLine : Qt::SolidLine);
            p.setPen(gp);
            const double fx = pageRc.width() / kRefW;
            const double fy = pageRc.height() / kRefH;
            const double offX = std::clamp(offsetMm_ * fx, 0.0, pageRc.width());
            const double offY = std::clamp(offsetMm_ * fy, 0.0, pageRc.height());
            const double insX = std::clamp(insetMm_ * fx, 0.0, pageRc.width() * 0.45);
            const double insY = std::clamp(insetMm_ * fy, 0.0, pageRc.height() * 0.45);
            if (edgeName == QLatin1String("left")) {
                p.drawLine(QPointF(pageRc.left() + offX, pageRc.top() + insY),
                           QPointF(pageRc.left() + offX, pageRc.bottom() - insY));
            } else if (edgeName == QLatin1String("right")) {
                p.drawLine(QPointF(pageRc.right() - offX, pageRc.top() + insY),
                           QPointF(pageRc.right() - offX, pageRc.bottom() - insY));
            } else if (edgeName == QLatin1String("top")) {
                p.drawLine(QPointF(pageRc.left() + insX, pageRc.top() + offY),
                           QPointF(pageRc.right() - insX, pageRc.top() + offY));
            } else if (edgeName == QLatin1String("bottom")) {
                p.drawLine(QPointF(pageRc.left() + insX, pageRc.bottom() - offY),
                           QPointF(pageRc.right() - insX, pageRc.bottom() - offY));
            } else if (edgeName == QLatin1String("vertical-center")) {
                const double cx = pageRc.center().x();
                p.drawLine(QPointF(cx, pageRc.top() + insY), QPointF(cx, pageRc.bottom() - insY));
            } else if (edgeName == QLatin1String("horizontal-center")) {
                const double cy = pageRc.center().y();
                p.drawLine(QPointF(pageRc.left() + insX, cy), QPointF(pageRc.right() - insX, cy));
            }
        };

        const double ph = height() - 28.0;
        const double pw = ph * (kRefW / kRefH);
        if (mirror_) {
            const double gap = 12.0;
            const double totalW = pw * 2.0 + gap;
            const double x0 = (width() - totalW) * 0.5;
            const double y0 = (height() - ph) * 0.5;
            QString evenEdge = edge_;
            if (edge_ == QLatin1String("left")) evenEdge = QStringLiteral("right");
            else if (edge_ == QLatin1String("right")) evenEdge = QStringLiteral("left");
            drawOnePage(QRectF(x0, y0, pw, ph), edge_);
            drawOnePage(QRectF(x0 + pw + gap, y0, pw, ph), evenEdge);
        } else {
            const double x0 = (width() - pw) * 0.5;
            const double y0 = (height() - ph) * 0.5;
            drawOnePage(QRectF(x0, y0, pw, ph), edge_);
        }
    }

private:
    bool darkTheme_ = false;
    QString edge_ = QStringLiteral("left");
    double offsetMm_ = 15.0;
    double insetMm_ = 5.0;
    bool dashed_ = true;
    bool mirror_ = false;
};

class CropPreviewWidget final : public QWidget {
public:
    explicit CropPreviewWidget(QImage thumb, bool darkTheme, QWidget* parent = nullptr)
        : QWidget(parent), thumb_(std::move(thumb)), darkTheme_(darkTheme) {
        setFixedSize(220, 240);
    }

    void setMarginsPct(double leftPct, double topPct, double rightPct, double bottomPct) {
        l_ = std::clamp(leftPct / 100.0, 0.0, 0.49);
        t_ = std::clamp(topPct / 100.0, 0.0, 0.49);
        r_ = std::clamp(rightPct / 100.0, 0.0, 0.49);
        b_ = std::clamp(bottomPct / 100.0, 0.0, 0.49);
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        p.fillRect(rect(), darkTheme_ ? QColor(0x1f, 0x1f, 0x1f) : QColor(0xeb, 0xee, 0xf2));
        p.setPen(QPen(darkTheme_ ? QColor(0x3a, 0x3a, 0x3a) : QColor(0xd0, 0xd4, 0xdc), 1.0));
        p.drawRoundedRect(rect().adjusted(0, 0, -1, -1), 6, 6);

        const QRect avail = rect().adjusted(14, 14, -14, -14);
        QSize pageSz(avail.width(), avail.height());
        if (!thumb_.isNull()) {
            pageSz = thumb_.size().scaled(avail.size(), Qt::KeepAspectRatio);
        } else {
            pageSz = QSize(210, 297).scaled(avail.size(), Qt::KeepAspectRatio);
        }
        const QRectF pageRc(
            avail.left() + (avail.width() - pageSz.width()) * 0.5,
            avail.top() + (avail.height() - pageSz.height()) * 0.5,
            pageSz.width(), pageSz.height());
        p.fillRect(pageRc, Qt::white);
        if (!thumb_.isNull()) {
            p.drawImage(pageRc, thumb_);
        }
        const QRectF keep(
            pageRc.left() + pageRc.width() * l_,
            pageRc.top() + pageRc.height() * t_,
            std::max(1.0, pageRc.width() * (1.0 - l_ - r_)),
            std::max(1.0, pageRc.height() * (1.0 - t_ - b_)));
        const QColor mask(0, 0, 0, 125);
        p.fillRect(QRectF(pageRc.left(), pageRc.top(), pageRc.width(), keep.top() - pageRc.top()), mask);
        p.fillRect(QRectF(pageRc.left(), keep.bottom(), pageRc.width(), pageRc.bottom() - keep.bottom()), mask);
        p.fillRect(QRectF(pageRc.left(), keep.top(), keep.left() - pageRc.left(), keep.height()), mask);
        p.fillRect(QRectF(keep.right(), keep.top(), pageRc.right() - keep.right(), keep.height()), mask);
        p.setPen(QPen(QColor(0x0f, 0x6c, 0xbd), 2.0));
        p.setBrush(Qt::NoBrush);
        p.drawRect(keep);
        p.setPen(QPen(darkTheme_ ? QColor(0x55, 0x55, 0x55) : QColor(0xb0, 0xb6, 0xc2), 1.0));
        p.drawRect(pageRc);
    }

private:
    QImage thumb_;
    bool darkTheme_ = false;
    double l_ = 0.0, t_ = 0.0, r_ = 0.0, b_ = 0.0;
};

bool buildPageScopeControls(
    QDialog& dlg,
    QFormLayout* form,
    bool defaultAllPages,
    QComboBox*& outScopeCombo,
    QLineEdit*& outRangeEdit) {
    outScopeCombo = new QComboBox(&dlg);
    outScopeCombo->addItem(trKo("현재 페이지"), 0);
    outScopeCombo->addItem(trKo("전체 페이지"), 1);
    outScopeCombo->addItem(trKo("페이지 범위 지정"), 2);
    outScopeCombo->setCurrentIndex(defaultAllPages ? 1 : 0);
    outRangeEdit = new QLineEdit(&dlg);
    outRangeEdit->setPlaceholderText(trKo("범위 예: 1-3, 5"));
    outRangeEdit->setEnabled(false);
    QObject::connect(outScopeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), &dlg, [outScopeCombo, outRangeEdit]() {
        outRangeEdit->setEnabled(outScopeCombo->currentData().toInt() == 2);
    });
    form->addRow(trKo("적용 범위"), outScopeCombo);
    form->addRow(trKo("페이지 범위"), outRangeEdit);
    return true;
}

} // namespace

struct EditorWindow::Impl {
    EditorWindow* self = nullptr;
    EditorLaunchOptions opts;
    QTemporaryDir tmp;
    PersistentEditorWorker worker;

    QString sourceCopy;
    QString currentPdf;
    QString recoveryPath;
    QJsonArray history;
    QJsonArray savedOps;
    int cursor = 0;
    int revision = 0;
    bool dirty = false;
    bool busy = false;
    bool darkTheme = false;
    bool docNight = false;
    bool organizerBaselineDirty = false;
    bool initialShown = false;

    bool inlineActive = false;
    bool inlineIsReplace = false;
    int inlinePage = -1;
    int inlineSpanIdx = -1;
    QPointF inlineOrigin;
    QString inlineInitialText;
    double inlineInitialSize = 12.0;
    QColor inlineInitialColor{0, 0, 0};
    QString inlineInitialFontKey = QStringLiteral("korea");
    bool inlineInitialCleanBg = false;
    bool inlineColorModified = false;
    QString inlineCustomFontFile;
    QColor inlineColor{0, 0, 0};
    QPointer<QLineEdit> inlineEdit;
    QPointer<QFrame> inlineBar;
    QPointer<QComboBox> inlineFontCombo;
    QPointer<QDoubleSpinBox> inlineSizeSpin;
    QPointer<QToolButton> inlineColorBtn;
    QPointer<QCheckBox> inlineCleanBgChk;

    QHash<int, QString> snapshots;
    QHash<QPair<int, int>, QJsonArray> spanCache;

    QToolBar* commandBar = nullptr;
    QFrame* modeBanner = nullptr;
    QLabel* modeBannerLabel = nullptr;
    QToolButton* modeBannerClose = nullptr;
    QStackedWidget* centerStack = nullptr;
    QWidget* workspaceHost = nullptr;
    QWidget* artboardPage = nullptr;
    QLabel* artboardSummaryLabel = nullptr;
    OrganizerGridList* artboardList = nullptr;
    std::shared_ptr<std::atomic<int>> artboardToken = std::make_shared<std::atomic<int>>(0);
    ReaderTab* reader = nullptr;

    QToolButton* toolsBtn = nullptr;
    QToolButton* saveMoreBtn = nullptr;
    QLabel* dirtyStatusLabel = nullptr;
    QLabel* renderDiagLabel = nullptr;
    QWidget* pageJumpBox = nullptr;
    QLineEdit* pageJumpEdit = nullptr;
    QIntValidator* pageJumpValidator = nullptr;
    QLabel* pageTotalLabel = nullptr;
    QWidget* zoomBox = nullptr;
    QToolButton* zoomStepOutBtn = nullptr;
    QSpinBox* zoomSpin = nullptr;
    QToolButton* zoomStepInBtn = nullptr;

    QAction* backToReaderAct = nullptr;
    QAction* saveAct = nullptr;
    QAction* saveAsAct = nullptr;
    QAction* undoAct = nullptr;
    QAction* redoAct = nullptr;
    QAction* selectToolAct = nullptr;
    QAction* handToolAct = nullptr;
    QAction* clickTextAct = nullptr;
    QAction* addTextAct = nullptr;
    QAction* dragCropAct = nullptr;
    QAction* dragRedactAct = nullptr;
    QAction* arrangeObjAct = nullptr;
    QAction* addRectObjAct = nullptr;
    QAction* addImgObjAct = nullptr;
    QAction* snapToggleAct = nullptr;
    QFrame* objectPanel = nullptr;
    QLabel* objInfoLabel = nullptr;
    QCheckBox* objSnapCheck = nullptr;
    QCheckBox* objAspectCheck = nullptr;
    QDoubleSpinBox* objSpins[4]{}; // X, Y, W, H in mm
    QWidget* objStyleBox = nullptr;
    QDoubleSpinBox* objLineWidthSpin = nullptr;
    QPushButton* objStrokeColorBtn = nullptr;
    QCheckBox* objFillCheck = nullptr;
    QPushButton* objFillColorBtn = nullptr;
    QPushButton* objReplaceImgBtn = nullptr;
    QPushButton* objDeleteBtn = nullptr;
    Dx12Canvas::CanvasEditorObject selectedObj;
    bool updatingObjSpins = false;
    QAction* stampAct = nullptr;
    bool hasPendingStamp = false;
    SignatureResult pendingStamp;
    QAction* pageOrganizerAct = nullptr;
    QAction* canvasBleedAct = nullptr;
    QAction* bindingGuidesAct = nullptr;
    QAction* watermarkAct = nullptr;
    QAction* fullOcrAct = nullptr;
    QAction* sidebarAct = nullptr;
    QAction* artboardViewAct = nullptr;
    QAction* rulersAct = nullptr;
    QAction* gridAct = nullptr;
    QAction* zoomInAct = nullptr;
    QAction* zoomOutAct = nullptr;
    QAction* fitWidthAct = nullptr;
    QAction* fitPageAct = nullptr;
    QAction* actualSizeAct = nullptr;
    QAction* rotateCcwAct = nullptr;
    QAction* rotateCwAct = nullptr;

    QJsonArray prefix(int n) const {
        QJsonArray ops;
        for (int i = 0; i < n && i < history.size(); ++i) ops.append(history.at(i));
        return ops;
    }

    QJsonArray resolveEditorTargetPages(int curPage, int pageCount, int scopeIdx, const QString& rangeText, bool* okOut) const {
        QJsonArray arr;
        if (okOut) *okOut = true;
        if (scopeIdx == 1) {
            for (int i = 0; i < pageCount; ++i) arr.append(i);
            return arr;
        }
        if (scopeIdx == 2) {
            const QVector<int> sel = parseSimplePageSelection(rangeText, pageCount);
            if (sel.isEmpty()) {
                warn(trKo("올바른 페이지 범위를 입력하세요."));
                if (okOut) *okOut = false;
                return arr;
            }
            for (int p : sel) arr.append(p);
            return arr;
        }
        arr.append(curPage);
        return arr;
    }

    QJsonArray targetPagesFor(int page, int count, bool allPages) const {
        QJsonArray arr;
        if (allPages) {
            for (int i = 0; i < count; ++i) arr.append(i);
        } else {
            arr.append(page);
        }
        return arr;
    }

    void warn(const QString& message) const {
        QMessageBox::warning(self, trKo("PDF 편집"), message);
    }

    void pruneSnapshots(int keepMinCursor = -1) {
        if (snapshots.size() <= kMaxSnapshots) return;
        QList<int> keys = snapshots.keys();
        std::sort(keys.begin(), keys.end());
        for (int k : keys) {
            if (snapshots.size() <= kMaxSnapshots) break;
            if (k == 0 || k == cursor || k == keepMinCursor) continue;
            const QString path = snapshots.take(k);
            if (path != sourceCopy && path != currentPdf) {
                QFile::remove(path);
            }
        }
    }

    void clearRedoSnapshots(int afterCursor) {
        QList<int> toRemove;
        for (auto it = snapshots.constBegin(); it != snapshots.constEnd(); ++it) {
            if (it.key() > afterCursor) {
                toRemove.append(it.key());
            }
        }
        for (int k : toRemove) {
            const QString path = snapshots.take(k);
            if (path != sourceCopy && path != currentPdf) {
                QFile::remove(path);
            }
        }
    }

    void updateTitleAndState() {
        const QString fileName = QFileInfo(opts.pdfPath).fileName();
        const QString title = (dirty ? QStringLiteral("* ") : QString()) +
                              trKo("PDF 편집 · ") + fileName;
        self->setWindowTitle(title);
        if (opts.onTitleChanged) {
            opts.onTitleChanged(title);
        }
        if (undoAct) undoAct->setEnabled(!busy && cursor > 0);
        if (redoAct) redoAct->setEnabled(!busy && cursor < history.size());
        if (saveAct) saveAct->setEnabled(!busy);
        if (commandBar) commandBar->setEnabled(!busy);
        if (dirtyStatusLabel) {
            if (dirty) {
                dirtyStatusLabel->setText(
                    trKo("수정됨 · %1개 작업").arg(cursor));
            } else {
                dirtyStatusLabel->setText(trKo("저장됨"));
            }
        }
        if (reader && reader->canvas() && reader->canvas()->hasDocument()) {
            const int count = reader->canvas()->pageCount();
            const int page = reader->canvas()->currentPage();
            if (pageJumpValidator) pageJumpValidator->setTop(std::max(1, count));
            if (pageJumpEdit && !pageJumpEdit->hasFocus()) {
                pageJumpEdit->setText(QString::number(page + 1));
            }
            if (pageTotalLabel) pageTotalLabel->setText(QStringLiteral("/ %1").arg(count));
            if (zoomSpin) {
                const int pct = std::clamp(
                    static_cast<int>(std::lround(reader->canvas()->zoom() * 100.0)), 25, 3200);
                zoomSpin->blockSignals(true);
                zoomSpin->setValue(pct);
                zoomSpin->blockSignals(false);
            }
        }
    }

    void syncModeBanner(Dx12Canvas::EditOverlayMode mode) {
        if (clickTextAct) clickTextAct->setChecked(mode == Dx12Canvas::EditOverlayMode::ClickText);
        if (addTextAct) addTextAct->setChecked(mode == Dx12Canvas::EditOverlayMode::AddText);
        if (dragCropAct) dragCropAct->setChecked(mode == Dx12Canvas::EditOverlayMode::DragCrop);
        if (dragRedactAct) dragRedactAct->setChecked(mode == Dx12Canvas::EditOverlayMode::DragRedact);
        if (arrangeObjAct) arrangeObjAct->setChecked(mode == Dx12Canvas::EditOverlayMode::ArrangeObjects);
        if (stampAct) stampAct->setChecked(mode == Dx12Canvas::EditOverlayMode::PlaceStamp);
        if (objectPanel) objectPanel->setVisible(mode == Dx12Canvas::EditOverlayMode::ArrangeObjects);
        if (selectToolAct) {
            selectToolAct->setChecked(mode == Dx12Canvas::EditOverlayMode::None &&
                                      reader->canvas()->toolMode() == Dx12Canvas::ToolMode::TextSelect);
        }
        if (handToolAct) {
            handToolAct->setChecked(mode == Dx12Canvas::EditOverlayMode::None &&
                                    reader->canvas()->toolMode() == Dx12Canvas::ToolMode::HandPan);
        }
        if (mode == Dx12Canvas::EditOverlayMode::ClickText) {
            modeBannerLabel->setText(trKo("클릭 텍스트 수정 모드 · 페이지 위 글자를 바로 클릭하세요 (ESC로 해제)"));
            modeBanner->setVisible(true);
        } else if (mode == Dx12Canvas::EditOverlayMode::AddText) {
            modeBannerLabel->setText(trKo("클릭 텍스트 추가 모드 · 글자를 넣을 위치를 클릭하세요 (ESC로 해제)"));
            modeBanner->setVisible(true);
        } else if (mode == Dx12Canvas::EditOverlayMode::DragCrop) {
            modeBannerLabel->setText(trKo("드래그 자르기 모드 · 남길 영역을 마우스로 드래그하세요 (ESC로 해제)"));
            modeBanner->setVisible(true);
        } else if (mode == Dx12Canvas::EditOverlayMode::DragRedact) {
            modeBannerLabel->setText(trKo("영구 먹칠 (리댁션) 모드 · 가릴 영역을 드래그하면 텍스트와 픽셀이 영구 삭제됩니다 (실행 취소 가능 · ESC로 해제)"));
            modeBanner->setVisible(true);
        } else if (mode == Dx12Canvas::EditOverlayMode::ArrangeObjects) {
            modeBannerLabel->setText(trKo("개체 배치 모드 · 이미지·사각형을 드래그해 이동/크기 조절하세요 (Ctrl: 안내선만 · Shift: 축 고정 · Delete: 삭제)"));
            modeBanner->setVisible(true);
            refreshEditorObjects();
        } else if (mode == Dx12Canvas::EditOverlayMode::PlaceStamp) {
            modeBannerLabel->setText(trKo("서명/도장 배치 모드 · 클릭하거나 드래그해 배치하세요 (Shift 자유 비율 · ESC로 취소)"));
            modeBanner->setVisible(true);
        } else {
            if (hasPendingStamp) {
                hasPendingStamp = false;
                reader->canvas()->clearStampPreview();
            }
            modeBanner->setVisible(false);
        }
    }

    bool reloadPreservingView(const QString& pdfPath, int editedPage, int targetPage, QString* errorOut) {
        const ReadingPosition savedView = reader->captureViewState();
        if (!reader->reloadEditedPdf(pdfPath, editedPage, errorOut)) {
            return false;
        }
        reader->applyViewState(savedView);
        const int pageCount = reader->canvas()->pageCount();
        if (targetPage >= 0 && pageCount > 0) {
            const int clampedTarget = std::clamp(targetPage, 0, pageCount - 1);
            const int clampedSaved = std::clamp(savedView.page, 0, pageCount - 1);
            if (clampedTarget != clampedSaved) {
                reader->canvas()->goToPage(clampedTarget);
            }
        }
        if (artboardViewAct && artboardViewAct->isChecked()) {
            refreshArtboardOverview();
        }
        return true;
    }

    void refreshArtboardOverview() {
        if (!artboardList || !reader || !reader->canvas() || currentPdf.isEmpty()) return;
        const int gen = artboardToken->fetch_add(1, std::memory_order_relaxed) + 1;
        const int count = reader->canvas()->pageCount();
        artboardList->clear();
        if (artboardSummaryLabel) {
            artboardSummaryLabel->setText(
                trKo("총 %1쪽 · 페이지를 클릭해 편집 화면으로 이동합니다.").arg(count));
        }
        const int curPage = reader->canvas()->currentPage();
        constexpr double kPtToMm = 25.4 / 72.0;
        for (int p = 0; p < count; ++p) {
            const QSizeF sz = reader->canvas()->pageSize(p);
            const double wMm = sz.width() * kPtToMm;
            const double hMm = sz.height() * kPtToMm;
            auto* item = new QListWidgetItem(
                trKo("%1쪽 · %2×%3mm").arg(p + 1).arg(qRound(wMm)).arg(qRound(hMm)));
            item->setData(Qt::UserRole, p);
            item->setData(Qt::UserRole + 1, p);
            item->setToolTip(trKo("%1페이지 (%2 × %3 mm)").arg(p + 1)
                                 .arg(wMm, 0, 'f', 1).arg(hMm, 0, 'f', 1));
            artboardList->addItem(item);
            if (p == curPage) artboardList->setCurrentRow(p);
        }
        // Lazy-render thumbnails via shared RasterWorkerPool with generation guard.
        const int maxImmediate = std::min(count, 40);
        const QString pdfSnapshot = currentPdf;
        const bool dark = darkTheme;
        QPointer<QListWidget> targetList(artboardList);
        auto token = artboardToken;
        for (int p = 0; p < maxImmediate; ++p) {
            RasterWorkerPool::instance().enqueueRenderBgra(
                2,
                trKo("아트보드 · p.%1").arg(p + 1),
                pdfSnapshot,
                p,
                0.5f,
                220,
                false,
                [token, gen]() { return token->load(std::memory_order_relaxed) != gen; },
                [targetList, token, gen, p, dark](QImage img) {
                    if (img.isNull() || token->load(std::memory_order_relaxed) != gen) return;
                    QMetaObject::invokeMethod(
                        qApp,
                        [targetList, token, gen, p, dark, img = std::move(img)]() {
                            if (!targetList || token->load(std::memory_order_relaxed) != gen) return;
                            if (p >= 0 && p < targetList->count()) {
                                targetList->item(p)->setData(
                                    Qt::UserRole + 2, frameOrganizerThumbnail(img, dark));
                                targetList->viewport()->update();
                            }
                        },
                        Qt::QueuedConnection);
                });
        }
    }

    void setArtboardOverviewVisible(bool visible) {
        if (!centerStack || !artboardPage || !workspaceHost) return;
        if (visible) {
            if (inlineActive) commitInlineTextSession();
            refreshArtboardOverview();
            centerStack->setCurrentWidget(artboardPage);
        } else {
            artboardToken->fetch_add(1, std::memory_order_relaxed);
            centerStack->setCurrentWidget(workspaceHost);
        }
        if (artboardViewAct) {
            artboardViewAct->blockSignals(true);
            artboardViewAct->setChecked(visible);
            artboardViewAct->blockSignals(false);
        }
    }

    void commitRecoveryAndDirty(const QJsonArray& activeOps) {
        dirty = organizerBaselineDirty || (activeOps != savedOps);
        if (dirty) {
            writeEditorRecovery(recoveryPath, opts.pdfPath, activeOps);
        } else {
            QFile::remove(recoveryPath);
        }
        updateTitleAndState();
    }

    void applySingleOp(const QJsonObject& op, int targetPage) {
        if (busy) return;
        const QString output = tmp.filePath(QStringLiteral("rev_%1.pdf").arg(++revision));
        busy = true;
        updateTitleAndState();
        QJsonObject reply;
        QString err;
        const QJsonArray delta{op};
        const bool ok = worker.request(self, QJsonObject{
            {QStringLiteral("source"), currentPdf},
            {QStringLiteral("operations"), delta},
            {QStringLiteral("output"), output},
            {QStringLiteral("preserve_xrefs"), true},
        }, &reply, &err);
        busy = false;
        if (!ok) {
            updateTitleAndState();
            warn(err);
            return;
        }
        PdfBridge::instance().propagatePassword(opts.pdfPath, output);
        const int editedPage = targetPageFromOp(op);
        QString reloadErr;
        if (!reloadPreservingView(output, editedPage, targetPage, &reloadErr)) {
            QFile::remove(output);
            updateTitleAndState();
            warn(reloadErr);
            return;
        }
        QJsonArray nextHistory = prefix(cursor);
        nextHistory.append(op);
        history = nextHistory;
        cursor = static_cast<int>(history.size());
        clearRedoSnapshots(cursor - 1);
        currentPdf = output;
        snapshots.insert(cursor, currentPdf);
        pruneSnapshots();
        spanCache.clear();
        commitRecoveryAndDirty(prefix(cursor));
        if (reader->canvas()->editOverlayMode() == Dx12Canvas::EditOverlayMode::ArrangeObjects) {
            refreshEditorObjects();
        }
    }

    void applyBatchFromSource(const QJsonArray& ops, int targetPage, bool replaceHistory) {
        if (busy) return;
        const QString output = tmp.filePath(QStringLiteral("rev_%1.pdf").arg(++revision));
        busy = true;
        updateTitleAndState();
        QJsonObject reply;
        QString err;
        const bool ok = worker.request(self, QJsonObject{
            {QStringLiteral("source"), sourceCopy},
            {QStringLiteral("operations"), ops},
            {QStringLiteral("output"), output},
            {QStringLiteral("preserve_xrefs"), true},
        }, &reply, &err);
        busy = false;
        if (!ok) {
            updateTitleAndState();
            warn(err);
            return;
        }
        PdfBridge::instance().propagatePassword(opts.pdfPath, output);
        QString reloadErr;
        if (!reloadPreservingView(output, -1, targetPage, &reloadErr)) {
            QFile::remove(output);
            updateTitleAndState();
            warn(reloadErr);
            return;
        }
        if (replaceHistory) {
            history = ops;
            clearRedoSnapshots(static_cast<int>(ops.size()));
        }
        cursor = static_cast<int>(ops.size());
        currentPdf = output;
        snapshots.insert(cursor, currentPdf);
        pruneSnapshots();
        spanCache.clear();
        commitRecoveryAndDirty(ops);
    }

    void jumpToCursor(int nextCursor) {
        if (busy) return;
        if (nextCursor < 0 || nextCursor > history.size() || nextCursor == cursor) return;
        const int targetPage = reader->canvas()->currentPage();
        const QString snap = snapshots.value(nextCursor);
        if (!snap.isEmpty() && QFile::exists(snap)) {
            // Instant 0 ms snapshot switch — no worker call!
            const int editedPage = (nextCursor < cursor)
                                       ? targetPageFromOp(history.at(cursor - 1).toObject())
                                       : targetPageFromOp(history.at(nextCursor - 1).toObject());
            QString err;
            if (reloadPreservingView(snap, editedPage, targetPage, &err)) {
                cursor = nextCursor;
                currentPdf = snap;
                spanCache.clear();
                commitRecoveryAndDirty(prefix(cursor));
                self->statusBar()->showMessage(
                    nextCursor == 0 ? trKo("원본 상태로 되돌렸습니다.")
                                    : trKo("작업 %1/%2").arg(cursor).arg(history.size()),
                    2000);
                if (reader->canvas()->editOverlayMode() == Dx12Canvas::EditOverlayMode::ArrangeObjects) {
                    refreshEditorObjects();
                }
                return;
            }
        }
        applyBatchFromSource(prefix(nextCursor), targetPage, false);
    }

    QJsonArray fetchSpansCached(int page, QString* errorOut) {
        const QPair<int, int> key(cursor, page);
        if (spanCache.contains(key)) {
            return spanCache.value(key);
        }
        QJsonObject reply;
        const bool ok = worker.request(self, QJsonObject{
            {QStringLiteral("tool"), QStringLiteral("inspect_spans")},
            {QStringLiteral("source"), currentPdf},
            {QStringLiteral("operations"), QJsonArray{}},
            {QStringLiteral("page"), page},
        }, &reply, errorOut);
        if (!ok) {
            return {};
        }
        const QJsonArray spans = reply.value(QStringLiteral("spans")).toArray();
        spanCache.insert(key, spans);
        return spans;
    }

    bool saveInPlace() {
        if (busy) return false;
        if (inlineActive) commitInlineTextSession();
        busy = true;
        updateTitleAndState();

        bool savedOk = false;
        QString err;
        // Policy: if the source has Illustrator private data and edits were made,
        // rewrite through the worker so stale Illustrator data is separated cleanly.
        bool mustSeparateIllustrator = false;
        if (cursor > 0 && !opts.pdfPath.isEmpty()) {
            QJsonObject inspReply;
            QString inspErr;
            if (worker.request(self, QJsonObject{
                    {QStringLiteral("tool"), QStringLiteral("inspect_pdfa")},
                    {QStringLiteral("source"), opts.pdfPath},
                }, &inspReply, &inspErr)) {
                mustSeparateIllustrator = inspReply.value(QStringLiteral("has_illustrator_data")).toBool(false);
            }
        }

        // Fast path: atomic write directly from currentPdf to opts.pdfPath.
        if (!mustSeparateIllustrator && !currentPdf.isEmpty() && QFile::exists(currentPdf)) {
            QFile src(currentPdf);
            QSaveFile dst(opts.pdfPath);
            if (src.open(QIODevice::ReadOnly) && dst.open(QIODevice::WriteOnly)) {
                bool copyOk = true;
                while (!src.atEnd()) {
                    const QByteArray block = src.read(1048576);
                    if (block.isEmpty() || dst.write(block) != block.size()) {
                        copyOk = false;
                        err = dst.errorString();
                        break;
                    }
                }
                if (copyOk && dst.commit()) {
                    savedOk = true;
                } else if (err.isEmpty()) {
                    err = dst.errorString();
                }
            }
        }

        // Fallback to worker write if direct atomic save failed (e.g. locked / special rewrite).
        if (!savedOk) {
            QJsonObject reply;
            if (organizerBaselineDirty) {
                QJsonObject req{
                    {QStringLiteral("source"), sourceCopy},
                    {QStringLiteral("output"), opts.pdfPath},
                    {QStringLiteral("operations"), prefix(cursor)},
                };
                if (mustSeparateIllustrator) req.insert(QStringLiteral("illustrator_compatible"), true);
                savedOk = worker.request(self, req, &reply, &err);
            } else {
                QJsonObject req{
                    {QStringLiteral("source"), opts.pdfPath},
                    {QStringLiteral("in_place"), true},
                    {QStringLiteral("operations"), prefix(cursor)},
                };
                if (mustSeparateIllustrator) req.insert(QStringLiteral("illustrator_compatible"), true);
                savedOk = worker.request(self, req, &reply, &err);
            }
        }

        busy = false;
        if (!savedOk) {
            updateTitleAndState();
            warn(err.isEmpty() ? trKo("문서를 저장할 수 없습니다.") : err);
            return false;
        }
        savedOps = prefix(cursor);
        organizerBaselineDirty = false;
        dirty = false;
        QFile::remove(recoveryPath);
        updateTitleAndState();
        if (opts.onSavedInPlace) opts.onSavedInPlace();
        if (mustSeparateIllustrator) {
            self->statusBar()->showMessage(
                trKo("문서를 저장했습니다 (오래된 Illustrator 편집 사본을 분리했습니다)."), 4500);
        } else {
            self->statusBar()->showMessage(trKo("문서를 저장했습니다."), 3000);
        }
        return true;
    }

    void saveAs() {
        if (busy) return;
        const SaveAsDialogResult res = showWindowsSavePdfDialog(
            self, trKo("다른 이름으로 저장"), opts.pdfPath, true,
            PdfBridge::instance().isEncrypted(opts.pdfPath));
        if (!res.accepted || res.filePath.isEmpty()) return;
        QString dest = res.filePath;
        if (!dest.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive)) dest += QStringLiteral(".pdf");
        if (res.options.hasAnyOption()) {
            if (!applySavePdfOptionsWithWorker(self, currentPdf, dest, QJsonArray{}, opts.pdfPath, res.options)) {
                return;
            }
            updateTitleAndState();
            self->statusBar()->showMessage(trKo("저장했습니다: %1").arg(QFileInfo(dest).fileName()), 3500);
            return;
        }
        if (QFileInfo(dest) == QFileInfo(opts.pdfPath)) {
            warn(trKo("원본과 다른 파일을 선택하세요."));
            return;
        }
        QFile src(currentPdf);
        QSaveFile dst(dest);
        if (!src.open(QIODevice::ReadOnly) || !dst.open(QIODevice::WriteOnly)) {
            warn(trKo("저장할 수 없습니다."));
            return;
        }
        while (!src.atEnd()) {
            const QByteArray block = src.read(1048576);
            if (block.isEmpty() || dst.write(block) != block.size()) {
                src.close();
                warn(trKo("복사 오류가 발생했습니다."));
                return;
            }
        }
        src.close();
        if (!dst.commit()) {
            warn(dst.errorString());
            return;
        }
        updateTitleAndState();
        self->statusBar()->showMessage(trKo("저장했습니다: %1").arg(QFileInfo(dest).fileName()), 3500);
    }

    void openCropDialog(int page, double initL, double initT, double initR, double initB) {
        QDialog d(self);
        styleSubDialog(d, darkTheme, trKo("여백 자르기"), 440);
        auto* root = new QHBoxLayout(&d);
        root->setContentsMargins(16, 16, 16, 14);
        root->setSpacing(14);
        const QImage thumb = PdfBridge::instance().renderBgra(currentPdf, page, 0.5f, 320);
        auto* preview = new CropPreviewWidget(thumb, darkTheme, &d);
        root->addWidget(preview, 0, Qt::AlignTop);

        auto* rightCol = new QVBoxLayout();
        auto* f = new QFormLayout();
        f->setSpacing(10);
        const double vals[4] = {initL, initT, initR, initB};
        QDoubleSpinBox* spins[4]{};
        for (int i = 0; i < 4; ++i) {
            spins[i] = new QDoubleSpinBox(&d);
            spins[i]->setRange(0.0, 48.0);
            spins[i]->setDecimals(1);
            spins[i]->setValue(qBound(0.0, vals[i], 48.0));
            spins[i]->setSuffix(QStringLiteral(" %"));
            QObject::connect(spins[i], qOverload<double>(&QDoubleSpinBox::valueChanged), &d, [preview, &spins]() {
                preview->setMarginsPct(spins[0]->value(), spins[1]->value(), spins[2]->value(), spins[3]->value());
            });
        }
        preview->setMarginsPct(spins[0]->value(), spins[1]->value(), spins[2]->value(), spins[3]->value());
        QComboBox* scopeCombo = nullptr;
        QLineEdit* rangeEdit = nullptr;
        f->addRow(trKo("왼쪽 제거"), spins[0]);
        f->addRow(trKo("위쪽 제거"), spins[1]);
        f->addRow(trKo("오른쪽 제거"), spins[2]);
        f->addRow(trKo("아래쪽 제거"), spins[3]);
        buildPageScopeControls(d, f, false, scopeCombo, rangeEdit);
        rightCol->addLayout(f);
        rightCol->addStretch(1);
        rightCol->addWidget(makeAccentButtons(d, trKo("자르기")));
        root->addLayout(rightCol, 1);
        if (d.exec() != QDialog::Accepted) return;
        const double f0 = spins[0]->value() / 100.0;
        const double f1 = spins[1]->value() / 100.0;
        const double f2 = 1.0 - spins[2]->value() / 100.0;
        const double f3 = 1.0 - spins[3]->value() / 100.0;
        if (f0 >= f2 || f1 >= f3) {
            warn(trKo("자를 여백이 너무 큽니다."));
            return;
        }
        bool scopeOk = false;
        const QJsonArray pages = resolveEditorTargetPages(
            page, reader->canvas()->pageCount(), scopeCombo->currentData().toInt(), rangeEdit->text(), &scopeOk);
        if (!scopeOk) return;
        applySingleOp(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("crop_pages")},
            {QStringLiteral("pages"), pages},
            {QStringLiteral("fractions"), QJsonArray{f0, f1, f2, f3}},
        }, page);
    }

    void commitObjectStyle() {
        if (updatingObjSpins || selectedObj.id.isEmpty() || selectedObj.kind != QLatin1String("rectangle")) return;
        const QColor sc = selectedObj.strokeColor.isValid() ? selectedObj.strokeColor : QColor(38, 99, 235);
        const bool fillOn = objFillCheck && objFillCheck->isChecked();
        const QColor fc = selectedObj.fillColor.isValid() ? selectedObj.fillColor : QColor(255, 255, 255);
        const double lw = objLineWidthSpin ? objLineWidthSpin->value() : selectedObj.lineWidth;
        QJsonObject op{
            {QStringLiteral("action"), QStringLiteral("move_object")},
            {QStringLiteral("page"), reader->canvas()->currentPage()},
            {QStringLiteral("id"), selectedObj.id},
            {QStringLiteral("rect"), QJsonArray{
                selectedObj.rect.left(), selectedObj.rect.top(),
                selectedObj.rect.right(), selectedObj.rect.bottom()}},
            {QStringLiteral("stroke"), QJsonArray{sc.redF(), sc.greenF(), sc.blueF()}},
            {QStringLiteral("fill"), fillOn ? QJsonValue(QJsonArray{fc.redF(), fc.greenF(), fc.blueF()})
                                            : QJsonValue(QJsonValue::Null)},
            {QStringLiteral("line_width"), lw},
        };
        applySingleOp(op, reader->canvas()->currentPage());
    }

    void syncObjectPanel(const Dx12Canvas::CanvasEditorObject& obj) {
        selectedObj = obj;
        const bool hasSel = !obj.id.isEmpty();
        const bool isRect = hasSel && obj.kind == QLatin1String("rectangle");
        updatingObjSpins = true;
        if (objInfoLabel) {
            if (!hasSel) {
                objInfoLabel->setText(trKo("페이지 위의 이미지나 사각형을 선택하세요."));
            } else {
                const QString kindLbl = isRect
                                            ? trKo("사각형 개체")
                                            : (obj.existing ? trKo("기존 PDF 이미지") : trKo("이미지 개체"));
                objInfoLabel->setText(kindLbl);
            }
        }
        const double vals[4] = {
            obj.rect.left() / kMmToPt,
            obj.rect.top() / kMmToPt,
            obj.rect.width() / kMmToPt,
            obj.rect.height() / kMmToPt,
        };
        for (int i = 0; i < 4; ++i) {
            if (!objSpins[i]) continue;
            objSpins[i]->setEnabled(hasSel);
            objSpins[i]->setValue(hasSel ? vals[i] : 0.0);
        }
        if (objStyleBox) objStyleBox->setVisible(isRect);
        if (objLineWidthSpin) {
            objLineWidthSpin->setEnabled(isRect);
            objLineWidthSpin->setValue(isRect ? std::clamp(obj.lineWidth, 0.25, 20.0) : 1.5);
        }
        if (objStrokeColorBtn) {
            objStrokeColorBtn->setEnabled(isRect);
            updateColorSwatchButton(objStrokeColorBtn, obj.strokeColor);
        }
        if (objFillCheck) {
            objFillCheck->setEnabled(isRect);
            objFillCheck->setChecked(isRect && obj.hasFill);
        }
        if (objFillColorBtn) {
            objFillColorBtn->setEnabled(isRect && obj.hasFill);
            updateColorSwatchButton(objFillColorBtn, obj.fillColor);
        }
        const bool isImg = hasSel && obj.kind == QLatin1String("image");
        if (objReplaceImgBtn) {
            objReplaceImgBtn->setVisible(isImg);
            objReplaceImgBtn->setEnabled(isImg);
        }
        if (objDeleteBtn) objDeleteBtn->setEnabled(hasSel);
        updatingObjSpins = false;
    }

    void replaceSelectedImageObject(int page, const QString& id) {
        if (id.isEmpty() || busy) return;
        const QString fp = QFileDialog::getOpenFileName(
            self, trKo("교체할 이미지 선택"), QString(),
            trKo("이미지 파일 (*.png *.jpg *.jpeg *.bmp *.webp);;모든 파일 (*.*)"));
        if (fp.isEmpty()) return;
        QImage img(fp);
        if (img.isNull()) {
            warn(trKo("이미지를 열 수 없습니다."));
            return;
        }
        QByteArray pngBytes;
        QBuffer buf(&pngBytes);
        buf.open(QIODevice::WriteOnly);
        img.save(&buf, "PNG");

        QRectF targetRect = selectedObj.rect;
        if (selectedObj.id == id && objAspectCheck && objAspectCheck->isChecked() &&
            selectedObj.rect.isValid() && selectedObj.rect.width() >= 1.0 && selectedObj.rect.height() >= 1.0) {
            const double newAspect = static_cast<double>(img.width()) / std::max(1, img.height());
            const double boxW = selectedObj.rect.width();
            const double boxH = selectedObj.rect.height();
            double nw = boxW;
            double nh = nw / std::max(0.05, newAspect);
            if (nh > boxH) {
                nh = boxH;
                nw = nh * newAspect;
            }
            const QPointF c = selectedObj.rect.center();
            targetRect = QRectF(c.x() - nw * 0.5, c.y() - nh * 0.5, nw, nh);
        }

        QJsonObject op{
            {QStringLiteral("action"), QStringLiteral("replace_image_object")},
            {QStringLiteral("page"), page},
            {QStringLiteral("id"), id},
            {QStringLiteral("image_base64"), QString::fromLatin1(pngBytes.toBase64())},
        };
        if (targetRect.isValid() && targetRect.width() >= 1.0 && targetRect.height() >= 1.0) {
            op.insert(QStringLiteral("rect"), QJsonArray{
                targetRect.left(), targetRect.top(), targetRect.right(), targetRect.bottom()});
        }
        applySingleOp(op, -1);
        refreshEditorObjects();
    }

    void refreshEditorObjects() {
        if (busy) return;
        if (!reader || !reader->canvas() || !reader->canvas()->hasDocument() || currentPdf.isEmpty()) return;
        const int page = reader->canvas()->currentPage();
        QJsonObject reply;
        QString err;
        if (!worker.request(self, QJsonObject{
                {QStringLiteral("tool"), QStringLiteral("inspect_objects")},
                {QStringLiteral("source"), currentPdf},
                {QStringLiteral("page"), page},
            }, &reply, &err)) {
            return;
        }
        QVector<Dx12Canvas::CanvasEditorObject> list;
        Dx12Canvas::CanvasEditorObject matchSel;
        for (const auto& v : reply.value(QStringLiteral("objects")).toArray()) {
            const QJsonObject o = v.toObject();
            const auto ra = o.value(QStringLiteral("rect")).toArray();
            if (ra.size() < 4) continue;
            Dx12Canvas::CanvasEditorObject item;
            item.id = o.value(QStringLiteral("id")).toString();
            item.kind = o.value(QStringLiteral("kind")).toString();
            item.rect = QRectF(QPointF(ra[0].toDouble(), ra[1].toDouble()),
                               QPointF(ra[2].toDouble(), ra[3].toDouble())).normalized();
            item.existing = o.value(QStringLiteral("existing")).toBool(false);
            const auto sa = o.value(QStringLiteral("stroke")).toArray();
            if (sa.size() >= 3) {
                item.strokeColor = QColor::fromRgbF(
                    std::clamp(sa[0].toDouble(), 0.0, 1.0),
                    std::clamp(sa[1].toDouble(), 0.0, 1.0),
                    std::clamp(sa[2].toDouble(), 0.0, 1.0));
            }
            const auto fa = o.value(QStringLiteral("fill")).toArray();
            if (fa.size() >= 3) {
                item.hasFill = true;
                item.fillColor = QColor::fromRgbF(
                    std::clamp(fa[0].toDouble(), 0.0, 1.0),
                    std::clamp(fa[1].toDouble(), 0.0, 1.0),
                    std::clamp(fa[2].toDouble(), 0.0, 1.0));
            }
            if (o.contains(QStringLiteral("line_width"))) {
                item.lineWidth = std::clamp(o.value(QStringLiteral("line_width")).toDouble(1.5), 0.25, 20.0);
            }
            if (item.id == selectedObj.id) matchSel = item;
            list.append(item);
        }
        reader->canvas()->setEditorObjects(page, list);
        reader->canvas()->setSelectedObjectId(matchSel.id);
        syncObjectPanel(matchSel);
    }

    void cancelInlineTextSession() {
        if (inlineEdit) {
            inlineEdit->removeEventFilter(self);
            inlineEdit->hide();
            inlineEdit->deleteLater();
            inlineEdit = nullptr;
        }
        if (inlineBar) {
            inlineBar->hide();
            inlineBar->deleteLater();
            inlineBar = nullptr;
        }
        inlineFontCombo = nullptr;
        inlineSizeSpin = nullptr;
        inlineColorBtn = nullptr;
        inlineCleanBgChk = nullptr;
        inlineActive = false;
        inlineIsReplace = false;
        inlinePage = -1;
        inlineSpanIdx = -1;
        inlineColorModified = false;
        inlineCustomFontFile.clear();
        if (reader && reader->canvas()) {
            reader->canvas()->setFocus(Qt::OtherFocusReason);
        }
    }

    bool hasInlineChanges() const {
        if (!inlineActive || !inlineEdit) return false;
        const QString text = inlineEdit->text();
        const double size = inlineSizeSpin ? inlineSizeSpin->value() : inlineInitialSize;
        const QString fontKey = inlineFontCombo ? inlineFontCombo->currentData().toString() : inlineInitialFontKey;
        const bool cleanBg = inlineCleanBgChk ? inlineCleanBgChk->isChecked() : inlineInitialCleanBg;
        if (!inlineIsReplace) return !text.isEmpty();
        return text != inlineInitialText ||
               std::abs(size - inlineInitialSize) >= 0.05 ||
               !inlineCustomFontFile.isEmpty() ||
               fontKey != inlineInitialFontKey ||
               (inlineColorModified && inlineColor != inlineInitialColor) ||
               cleanBg != inlineInitialCleanBg;
    }

    void commitInlineTextSession() {
        if (!inlineActive || !inlineEdit) return;
        const bool isReplace = inlineIsReplace;
        const int page = inlinePage;
        const int spanIdx = inlineSpanIdx;
        const QPointF originPt = inlineOrigin;
        const QString initialText = inlineInitialText;
        const double initialSize = inlineInitialSize;
        const QString initialFontKey = inlineInitialFontKey;
        const bool initialCleanBg = inlineInitialCleanBg;
        const bool colorModified = inlineColorModified && (inlineColor != inlineInitialColor);
        const QString text = inlineEdit->text();
        const double size = inlineSizeSpin ? inlineSizeSpin->value() : initialSize;
        const bool sizeChanged = std::abs(size - initialSize) >= 0.05;
        const QString fontKey = inlineFontCombo ? inlineFontCombo->currentData().toString() : initialFontKey;
        const bool fontChanged = !inlineCustomFontFile.isEmpty() || (fontKey != initialFontKey);
        const QString customFont = inlineCustomFontFile;
        const QColor color = inlineColor;
        const bool cleanBg = inlineCleanBgChk && inlineCleanBgChk->isChecked();
        const bool bgChanged = (cleanBg != initialCleanBg);
        cancelInlineTextSession();

        if (!isReplace && text.isEmpty()) return;
        if (isReplace && text == initialText && !sizeChanged && !fontChanged && !colorModified && !bgChanged) {
            return;
        }

        const QJsonArray colorArr{color.redF(), color.greenF(), color.blueF()};
        if (isReplace) {
            QJsonObject op{
                {QStringLiteral("action"), QStringLiteral("replace")},
                {QStringLiteral("page"), page},
                {QStringLiteral("index"), spanIdx},
                {QStringLiteral("original"), initialText},
                {QStringLiteral("text"), text},
                {QStringLiteral("clean_background"), cleanBg},
            };
            if (sizeChanged) op.insert(QStringLiteral("size"), size);
            if (colorModified) op.insert(QStringLiteral("color"), colorArr);
            if (!customFont.isEmpty()) op.insert(QStringLiteral("fontfile"), customFont);
            else if (fontChanged && fontKey != QLatin1String("custom")) op.insert(QStringLiteral("font"), fontKey);
            applySingleOp(op, -1);
        } else {
            QJsonObject op{
                {QStringLiteral("action"), QStringLiteral("text")},
                {QStringLiteral("page"), page},
                {QStringLiteral("x"), originPt.x()},
                {QStringLiteral("y"), originPt.y()},
                {QStringLiteral("text"), text},
                {QStringLiteral("size"), size},
                {QStringLiteral("color"), colorArr},
            };
            if (cleanBg) op.insert(QStringLiteral("bg"), QJsonArray{1.0, 1.0, 1.0});
            if (!customFont.isEmpty()) op.insert(QStringLiteral("fontfile"), customFont);
            else if (fontChanged && fontKey != QLatin1String("custom")) op.insert(QStringLiteral("font"), fontKey);
            applySingleOp(op, -1);
        }
    }

    void openInlineTextSession(int page, const QPointF& originPt, const QRectF& bbox, int spanIdx,
                               const QString& initialText, double initialSize, bool isScanned,
                               const QColor& initialColor = QColor(0, 0, 0)) {
        cancelInlineTextSession();
        if (!reader || !reader->canvas()) return;
        Dx12Canvas* canvas = reader->canvas();
        const QRect cr = canvas->pageRectToCanvasRect(page, bbox);

        inlineActive = true;
        inlineIsReplace = (spanIdx >= 0);
        inlinePage = page;
        inlineSpanIdx = spanIdx;
        inlineOrigin = originPt;
        inlineInitialText = initialText;
        inlineInitialSize = std::clamp(initialSize, 4.0, 200.0);
        inlineInitialColor = initialColor;
        inlineInitialFontKey = QStringLiteral("korea");
        inlineInitialCleanBg = isScanned;
        inlineColorModified = false;
        inlineCustomFontFile.clear();
        inlineColor = initialColor;

        const QString bgHex = darkTheme ? QStringLiteral("#23262b") : QStringLiteral("#ffffff");
        const QString fgHex = darkTheme ? QStringLiteral("#f3f4f6") : QStringLiteral("#111827");
        const QString barBg = darkTheme ? QStringLiteral("#2b2f36") : QStringLiteral("#f8fafc");
        const QString barBorder = darkTheme ? QStringLiteral("#3f4550") : QStringLiteral("#cbd5e1");

        auto* edit = new QLineEdit(initialText, canvas);
        inlineEdit = edit;
        edit->setObjectName(QStringLiteral("inlineCanvasTextEdit"));
        edit->setPlaceholderText(trKo("내용 입력 (Enter: 적용, Esc: 취소)"));
        edit->setStyleSheet(
            QStringLiteral("QLineEdit { background: %1; color: %2; border: 1.5px solid #0f6cbd; "
                           "border-radius: 3px; padding: 1px 4px; }")
                .arg(bgHex, fgHex));
        QFont f = edit->font();
        f.setPixelSize(std::clamp(qRound(initialSize * canvas->zoom()), 11, 44));
        edit->setFont(f);
        const int editW = std::clamp(std::max(cr.width() + 36, 160), 120, std::max(160, canvas->width() - 16));
        const int editH = std::max(cr.height() + 6, 26);
        const int editX = std::clamp(cr.left() - 2, 6, std::max(6, canvas->width() - editW - 6));
        const int editY = std::clamp(cr.top() - 2, 6, std::max(6, canvas->height() - editH - 6));
        edit->setGeometry(editX, editY, editW, editH);
        edit->installEventFilter(self);
        QObject::connect(edit, &QLineEdit::returnPressed, self, [this]() { commitInlineTextSession(); });

        auto* bar = new QFrame(canvas);
        inlineBar = bar;
        bar->setObjectName(QStringLiteral("inlineCanvasFormatBar"));
        bar->setStyleSheet(
            QStringLiteral("QFrame#inlineCanvasFormatBar { background: %1; border: 1px solid %2; border-radius: 6px; } "
                           "QFrame#inlineCanvasFormatBar QCheckBox { color: %3; } "
                           "QFrame#inlineCanvasFormatBar QToolButton { padding: 2px 6px; border-radius: 4px; color: %3; } "
                           "QFrame#inlineCanvasFormatBar QToolButton[accent=\"true\"] { background: #0f6cbd; color: #ffffff; border: 0; }")
                .arg(barBg, barBorder, fgHex));
        auto* bl = new QHBoxLayout(bar);
        bl->setContentsMargins(6, 3, 6, 3);
        bl->setSpacing(4);

        auto* fontCombo = new QComboBox(bar);
        inlineFontCombo = fontCombo;
        fontCombo->addItem(trKo("기본(한글)"), QStringLiteral("korea"));
        fontCombo->addItem(QStringLiteral("Helvetica"), QStringLiteral("helv"));
        fontCombo->addItem(QStringLiteral("Times"), QStringLiteral("tiro"));
        fontCombo->addItem(QStringLiteral("Courier"), QStringLiteral("cour"));
        fontCombo->addItem(trKo("파일 선택…"), QStringLiteral("custom"));
        fontCombo->setFixedWidth(104);
        QObject::connect(fontCombo, qOverload<int>(&QComboBox::activated), self, [this, fontCombo]() {
            if (fontCombo->currentData().toString() != QLatin1String("custom")) {
                inlineCustomFontFile.clear();
                if (inlineEdit) inlineEdit->setFocus();
                return;
            }
            const QString fp = QFileDialog::getOpenFileName(
                self, trKo("글꼴 파일 선택"), QString(), QStringLiteral("Fonts (*.ttf *.otf)"));
            if (!fp.isEmpty()) {
                inlineCustomFontFile = fp;
                fontCombo->setItemText(fontCombo->currentIndex(), QFileInfo(fp).fileName());
            } else {
                fontCombo->setCurrentIndex(0);
            }
            if (inlineEdit) inlineEdit->setFocus();
        });

        auto* sizeSpin = new QDoubleSpinBox(bar);
        inlineSizeSpin = sizeSpin;
        sizeSpin->setRange(4.0, 200.0);
        sizeSpin->setDecimals(1);
        sizeSpin->setSuffix(QStringLiteral(" pt"));
        sizeSpin->setValue(std::clamp(initialSize, 4.0, 200.0));
        sizeSpin->setFixedWidth(68);

        auto* colorBtn = new QToolButton(bar);
        inlineColorBtn = colorBtn;
        colorBtn->setFixedSize(22, 22);
        colorBtn->setToolTip(trKo("글자 색상 선택"));
        colorBtn->setStyleSheet(QStringLiteral("QToolButton { background: %1; border: 1px solid %2; border-radius: 3px; }")
                                    .arg(inlineColor.name(), barBorder));
        QObject::connect(colorBtn, &QToolButton::clicked, self, [this, colorBtn, barBorder]() {
            const QColor c = QColorDialog::getColor(inlineColor, self, trKo("글자 색상 선택"));
            if (c.isValid()) {
                inlineColor = c;
                inlineColorModified = true;
                colorBtn->setStyleSheet(
                    QStringLiteral("QToolButton { background: %1; border: 1px solid %2; border-radius: 3px; }")
                        .arg(c.name(), barBorder));
            }
            if (inlineEdit) inlineEdit->setFocus();
        });

        auto* cleanBgChk = new QCheckBox(
            inlineIsReplace ? trKo("배경 정리") : trKo("흰 배경"), bar);
        inlineCleanBgChk = cleanBgChk;
        cleanBgChk->setChecked(isScanned);

        auto* applyBtn = new QToolButton(bar);
        applyBtn->setText(trKo("적용"));
        applyBtn->setProperty("accent", true);
        applyBtn->setCursor(Qt::PointingHandCursor);
        QObject::connect(applyBtn, &QToolButton::clicked, self, [this]() { commitInlineTextSession(); });

        auto* cancelBtn = new QToolButton(bar);
        cancelBtn->setText(trKo("취소"));
        cancelBtn->setCursor(Qt::PointingHandCursor);
        QObject::connect(cancelBtn, &QToolButton::clicked, self, [this]() { cancelInlineTextSession(); });

        bl->addWidget(fontCombo);
        bl->addWidget(sizeSpin);
        bl->addWidget(colorBtn);
        bl->addWidget(cleanBgChk);
        bl->addWidget(applyBtn);
        bl->addWidget(cancelBtn);
        bar->adjustSize();

        const int bx = std::clamp(editX, 6, std::max(6, canvas->width() - bar->width() - 6));
        int by = editY - bar->height() - 6;
        if (by < 6) by = std::min(std::max(6, canvas->height() - bar->height() - 6), editY + editH + 6);
        bar->move(bx, by);

        edit->show();
        bar->show();
        edit->raise();
        bar->raise();
        edit->selectAll();
        edit->setFocus(Qt::MouseFocusReason);
    }

    void hitTestAndEditTextAt(int page, const QPointF& pt, bool showMissBanner) {
        QString err;
        const QJsonArray spans = fetchSpansCached(page, &err);
        if (!err.isEmpty()) {
            warn(err);
            return;
        }
        int bestIdx = -1;
        double bestDist = std::numeric_limits<double>::max();
        for (int i = 0; i < spans.size(); ++i) {
            const auto b = spans.at(i).toObject().value(QStringLiteral("bbox")).toArray();
            if (b.size() < 4) continue;
            const QRectF r(QPointF(b[0].toDouble(), b[1].toDouble()),
                           QPointF(b[2].toDouble(), b[3].toDouble()));
            if (!r.adjusted(-4.0, -4.0, 4.0, 4.0).contains(pt)) continue;
            const double d = QPointF(r.center() - pt).manhattanLength();
            if (d < bestDist) {
                bestDist = d;
                bestIdx = i;
            }
        }
        if (bestIdx < 0) {
            if (showMissBanner && modeBannerLabel && modeBanner) {
                modeBannerLabel->setText(
                    trKo("클릭한 위치에 편집할 텍스트가 없습니다. 글자 위를 클릭해 주세요 (ESC로 해제)"));
                modeBanner->setVisible(true);
            }
            return;
        }
        const QJsonObject sp = spans.at(bestIdx).toObject();
        const auto ba = sp.value(QStringLiteral("bbox")).toArray();
        const QRectF sRect = (ba.size() >= 4)
                                 ? QRectF(QPointF(ba[0].toDouble(), ba[1].toDouble()),
                                          QPointF(ba[2].toDouble(), ba[3].toDouble())).normalized()
                                 : QRectF(pt.x(), pt.y() - 12.0, 140.0, 18.0);
        QColor spanColor(0, 0, 0);
        const auto ca = sp.value(QStringLiteral("color")).toArray();
        if (ca.size() >= 3) {
            spanColor = QColor::fromRgbF(
                std::clamp(ca[0].toDouble(), 0.0, 1.0),
                std::clamp(ca[1].toDouble(), 0.0, 1.0),
                std::clamp(ca[2].toDouble(), 0.0, 1.0));
        }
        openInlineTextSession(page, sRect.bottomLeft(), sRect, bestIdx,
                              sp.value(QStringLiteral("text")).toString(),
                              sp.value(QStringLiteral("size")).toDouble(12.0),
                              sp.value(QStringLiteral("is_scanned")).toBool(false),
                              spanColor);
    }

    void openReplaceDialog(int page, int idx, const QJsonObject& obj) {
        const QString original = obj.value(QStringLiteral("text")).toString();
        const double origSize = obj.value(QStringLiteral("size")).toDouble(12.0);
        const bool isScanned = obj.value(QStringLiteral("is_scanned")).toBool(false);

        QDialog d(self);
        styleSubDialog(d, darkTheme, trKo("텍스트 수정"), 420);
        auto* f = new QFormLayout(&d);
        f->setContentsMargins(16, 16, 16, 14);
        f->setSpacing(10);
        auto* textEdit = new QLineEdit(original, &d);
        textEdit->selectAll();
        auto* sizeSpin = new QDoubleSpinBox(&d);
        sizeSpin->setRange(4.0, 200.0);
        sizeSpin->setValue(origSize);
        sizeSpin->setSuffix(QStringLiteral(" pt"));
        auto* cleanBgChk = new QCheckBox(trKo("스캔본 배경 정리 (주변 배경색으로 기존 이미지 글자 덮기)"), &d);
        cleanBgChk->setChecked(isScanned);
        f->addRow(trKo("새 내용"), textEdit);
        f->addRow(trKo("글자 크기"), sizeSpin);
        f->addRow(cleanBgChk);
        f->addRow(makeAccentButtons(d, trKo("수정")));
        if (d.exec() != QDialog::Accepted) return;
        if (textEdit->text() == original && qAbs(sizeSpin->value() - origSize) < 0.05 &&
            cleanBgChk->isChecked() == isScanned && !isScanned) {
            return;
        }
        applySingleOp(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("replace")},
            {QStringLiteral("page"), page},
            {QStringLiteral("index"), idx},
            {QStringLiteral("original"), original},
            {QStringLiteral("text"), textEdit->text()},
            {QStringLiteral("size"), sizeSpin->value()},
            {QStringLiteral("clean_background"), cleanBgChk->isChecked()},
        }, page);
    }

    void openAddTextDialog(int page, double x, double y, bool showCoords) {
        QDialog d(self);
        styleSubDialog(d, darkTheme, trKo("텍스트 추가"), 400);
        auto* f = new QFormLayout(&d);
        f->setContentsMargins(16, 16, 16, 14);
        f->setSpacing(10);
        auto* textEdit = new QLineEdit(&d);
        auto* sizeSpin = new QSpinBox(&d);
        sizeSpin->setRange(4, 200);
        sizeSpin->setValue(12);
        sizeSpin->setSuffix(QStringLiteral(" pt"));
        auto* xSpin = new QDoubleSpinBox(&d);
        auto* ySpin = new QDoubleSpinBox(&d);
        xSpin->setRange(0.0, 100000.0); xSpin->setDecimals(1); xSpin->setValue(x); xSpin->setSuffix(QStringLiteral(" pt"));
        ySpin->setRange(0.0, 100000.0); ySpin->setDecimals(1); ySpin->setValue(y); ySpin->setSuffix(QStringLiteral(" pt"));
        auto* bgChk = new QCheckBox(trKo("배경 흰색으로 덮기 (스캔본 위에 쓰기)"), &d);
        f->addRow(trKo("내용"), textEdit);
        f->addRow(trKo("글자 크기"), sizeSpin);
        if (showCoords) {
            f->addRow(trKo("가로 위치 (X)"), xSpin);
            f->addRow(trKo("세로 위치 (Y)"), ySpin);
        }
        f->addRow(bgChk);
        f->addRow(makeAccentButtons(d, trKo("추가")));
        textEdit->setFocus();
        if (d.exec() != QDialog::Accepted || textEdit->text().isEmpty()) return;
        QJsonObject op{
            {QStringLiteral("action"), QStringLiteral("text")},
            {QStringLiteral("page"), page},
            {QStringLiteral("x"), showCoords ? xSpin->value() : x},
            {QStringLiteral("y"), showCoords ? ySpin->value() : y},
            {QStringLiteral("text"), textEdit->text()},
            {QStringLiteral("size"), sizeSpin->value()},
        };
        if (bgChk->isChecked()) {
            op.insert(QStringLiteral("bg"), QJsonArray{1.0, 1.0, 1.0});
        }
        applySingleOp(op, page);
    }

    void openCanvasBleedDialog() {
        const int page = reader->canvas()->currentPage();
        const QSizeF curPt = reader->canvas()->pageSize(page);
        const QSizeF curMm(curPt.width() / kMmToPt, curPt.height() / kMmToPt);
        QDialog d(self);
        styleSubDialog(d, darkTheme, trKo("캔버스 크기 및 도련 설정"), 410);
        auto* f = new QFormLayout(&d);
        f->setContentsMargins(16, 16, 16, 14);
        f->setSpacing(9);
        auto* preset = new QComboBox(&d);
        preset->addItem(
            trKo("현재 페이지 크기 (%1 × %2 mm)").arg(curMm.width(), 0, 'f', 1).arg(curMm.height(), 0, 'f', 1),
            curMm);
        preset->addItem(QStringLiteral("A4 (210 × 297 mm)"), QSizeF(210, 297));
        preset->addItem(QStringLiteral("A3 (297 × 420 mm)"), QSizeF(297, 420));
        preset->addItem(QStringLiteral("B5 (176 × 250 mm)"), QSizeF(176, 250));
        preset->addItem(QStringLiteral("Letter (215.9 × 279.4 mm)"), QSizeF(215.9, 279.4));
        auto* wSpin = new QDoubleSpinBox(&d);
        auto* hSpin = new QDoubleSpinBox(&d);
        wSpin->setRange(20, 2000); wSpin->setValue(curMm.width()); wSpin->setSuffix(QStringLiteral(" mm"));
        hSpin->setRange(20, 2000); hSpin->setValue(curMm.height()); hSpin->setSuffix(QStringLiteral(" mm"));
        auto* applySize = new QCheckBox(trKo("캔버스 크기 변경"), &d);
        applySize->setChecked(true);
        auto* applyBleed = new QCheckBox(trKo("도련 여백 추가"), &d);
        auto* uniformBleed = new QCheckBox(trKo("사방 동일 도련"), &d);
        uniformBleed->setChecked(true);
        QDoubleSpinBox* bleedSpins[4]{};
        for (int i = 0; i < 4; ++i) {
            bleedSpins[i] = new QDoubleSpinBox(&d);
            bleedSpins[i]->setRange(0, 50);
            bleedSpins[i]->setValue(3.0);
            bleedSpins[i]->setSuffix(QStringLiteral(" mm"));
        }
        auto syncBleedEnabled = [&]() {
            const bool on = applyBleed->isChecked();
            const bool uni = uniformBleed->isChecked();
            uniformBleed->setEnabled(on);
            bleedSpins[0]->setEnabled(on);
            for (int i = 1; i < 4; ++i) bleedSpins[i]->setEnabled(on && !uni);
            if (on && uni) {
                const double v = bleedSpins[0]->value();
                for (int i = 1; i < 4; ++i) bleedSpins[i]->setValue(v);
            }
        };
        QObject::connect(preset, QOverload<int>::of(&QComboBox::currentIndexChanged), &d, [&]() {
            const QSizeF mm = preset->currentData().toSizeF();
            wSpin->setValue(mm.width());
            hSpin->setValue(mm.height());
        });
        QObject::connect(applyBleed, &QCheckBox::toggled, &d, syncBleedEnabled);
        QObject::connect(uniformBleed, &QCheckBox::toggled, &d, syncBleedEnabled);
        QObject::connect(bleedSpins[0], qOverload<double>(&QDoubleSpinBox::valueChanged), &d, [&](double v) {
            if (uniformBleed->isChecked()) {
                for (int i = 1; i < 4; ++i) bleedSpins[i]->setValue(v);
            }
        });
        syncBleedEnabled();
        QComboBox* scopeCombo = nullptr;
        QLineEdit* rangeEdit = nullptr;
        f->addRow(trKo("프리셋"), preset);
        f->addRow(applySize);
        f->addRow(trKo("너비"), wSpin);
        f->addRow(trKo("높이"), hSpin);
        f->addRow(applyBleed);
        f->addRow(uniformBleed);
        f->addRow(trKo("왼쪽 도련"), bleedSpins[0]);
        f->addRow(trKo("위쪽 도련"), bleedSpins[1]);
        f->addRow(trKo("오른쪽 도련"), bleedSpins[2]);
        f->addRow(trKo("아래쪽 도련"), bleedSpins[3]);
        buildPageScopeControls(d, f, false, scopeCombo, rangeEdit);
        f->addRow(makeAccentButtons(d));
        if (d.exec() != QDialog::Accepted) return;
        bool scopeOk = false;
        const QJsonArray pages = resolveEditorTargetPages(
            page, reader->canvas()->pageCount(), scopeCombo->currentData().toInt(), rangeEdit->text(), &scopeOk);
        if (!scopeOk) return;
        if (applySize->isChecked()) {
            applySingleOp(QJsonObject{
                {QStringLiteral("action"), QStringLiteral("canvas_size")},
                {QStringLiteral("pages"), pages},
                {QStringLiteral("width"), wSpin->value() * kMmToPt},
                {QStringLiteral("height"), hSpin->value() * kMmToPt},
            }, page);
        }
        const double lPt = bleedSpins[0]->value() * kMmToPt;
        const double tPt = (uniformBleed->isChecked() ? bleedSpins[0]->value() : bleedSpins[1]->value()) * kMmToPt;
        const double rPt = (uniformBleed->isChecked() ? bleedSpins[0]->value() : bleedSpins[2]->value()) * kMmToPt;
        const double bPt = (uniformBleed->isChecked() ? bleedSpins[0]->value() : bleedSpins[3]->value()) * kMmToPt;
        if (applyBleed->isChecked() && (lPt > 0.0 || tPt > 0.0 || rPt > 0.0 || bPt > 0.0)) {
            applySingleOp(QJsonObject{
                {QStringLiteral("action"), QStringLiteral("bleed")},
                {QStringLiteral("pages"), pages},
                {QStringLiteral("left"), lPt},
                {QStringLiteral("top"), tPt},
                {QStringLiteral("right"), rPt},
                {QStringLiteral("bottom"), bPt},
            }, page);
        }
    }

    void openBindingGuidesDialog() {
        QDialog d(self);
        styleSubDialog(d, darkTheme, trKo("제본/접지 안내선 추가"), 440);
        auto* root = new QVBoxLayout(&d);
        root->setContentsMargins(16, 16, 16, 14);
        root->setSpacing(10);
        auto* preview = new BindingGuidePreviewWidget(darkTheme, &d);
        root->addWidget(preview, 0, Qt::AlignHCenter);
        auto* f = new QFormLayout();
        f->setSpacing(9);
        auto* edgeCombo = new QComboBox(&d);
        edgeCombo->addItem(trKo("왼쪽 기준"), QStringLiteral("left"));
        edgeCombo->addItem(trKo("오른쪽 기준"), QStringLiteral("right"));
        edgeCombo->addItem(trKo("위쪽 기준"), QStringLiteral("top"));
        edgeCombo->addItem(trKo("아래쪽 기준"), QStringLiteral("bottom"));
        edgeCombo->addItem(trKo("세로 중앙"), QStringLiteral("vertical-center"));
        edgeCombo->addItem(trKo("가로 중앙"), QStringLiteral("horizontal-center"));
        auto* offsetSpin = new QDoubleSpinBox(&d);
        offsetSpin->setRange(0.0, 200.0); offsetSpin->setValue(15.0); offsetSpin->setSuffix(QStringLiteral(" mm"));
        auto* insetSpin = new QDoubleSpinBox(&d);
        insetSpin->setRange(0.0, 100.0); insetSpin->setValue(5.0); insetSpin->setSuffix(QStringLiteral(" mm"));
        auto* dashedChk = new QCheckBox(trKo("점선으로 그리기"), &d); dashedChk->setChecked(true);
        auto* mirrorChk = new QCheckBox(trKo("홀/짝수 페이지 좌우 대칭"), &d);
        auto syncPreview = [&]() {
            preview->setParams(
                edgeCombo->currentData().toString(),
                offsetSpin->value(),
                insetSpin->value(),
                dashedChk->isChecked(),
                mirrorChk->isChecked());
        };
        QObject::connect(edgeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), &d, syncPreview);
        QObject::connect(offsetSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), &d, syncPreview);
        QObject::connect(insetSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), &d, syncPreview);
        QObject::connect(dashedChk, &QCheckBox::toggled, &d, syncPreview);
        QObject::connect(mirrorChk, &QCheckBox::toggled, &d, syncPreview);
        syncPreview();
        QComboBox* scopeCombo = nullptr;
        QLineEdit* rangeEdit = nullptr;
        f->addRow(trKo("위치"), edgeCombo);
        f->addRow(trKo("가장자리 거리"), offsetSpin);
        f->addRow(trKo("끝 여백"), insetSpin);
        f->addRow(dashedChk);
        f->addRow(mirrorChk);
        buildPageScopeControls(d, f, true, scopeCombo, rangeEdit);
        root->addLayout(f);
        root->addWidget(makeAccentButtons(d));
        if (d.exec() != QDialog::Accepted) return;
        const int page = reader->canvas()->currentPage();
        bool scopeOk = false;
        const QJsonArray pages = resolveEditorTargetPages(
            page, reader->canvas()->pageCount(), scopeCombo->currentData().toInt(), rangeEdit->text(), &scopeOk);
        if (!scopeOk) return;
        applySingleOp(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("binding_guides")},
            {QStringLiteral("pages"), pages},
            {QStringLiteral("edge"), edgeCombo->currentData().toString()},
            {QStringLiteral("offset"), offsetSpin->value() * kMmToPt},
            {QStringLiteral("inset"), insetSpin->value() * kMmToPt},
            {QStringLiteral("dashed"), dashedChk->isChecked()},
            {QStringLiteral("mirror"), mirrorChk->isChecked()},
        }, page);
    }

    void openWatermarkDialog() {
        QDialog d(self);
        styleSubDialog(d, darkTheme, trKo("워터마크 추가"), 380);
        auto* f = new QFormLayout(&d);
        f->setContentsMargins(16, 16, 16, 14);
        f->setSpacing(10);
        auto* textEdit = new QLineEdit(QStringLiteral("DRAFT"), &d);
        auto* sizeSpin = new QSpinBox(&d); sizeSpin->setRange(8, 200); sizeSpin->setValue(42); sizeSpin->setSuffix(QStringLiteral(" pt"));
        auto* opSpin = new QSpinBox(&d); opSpin->setRange(5, 100); opSpin->setValue(20); opSpin->setSuffix(QStringLiteral(" %"));
        auto* angleSpin = new QSpinBox(&d); angleSpin->setRange(-90, 90); angleSpin->setValue(-35); angleSpin->setSuffix(QStringLiteral("°"));
        auto* allChk = new QCheckBox(trKo("모든 페이지에 적용"), &d); allChk->setChecked(true);
        f->addRow(trKo("문구"), textEdit);
        f->addRow(trKo("글자 크기"), sizeSpin);
        f->addRow(trKo("투명도"), opSpin);
        f->addRow(trKo("각도"), angleSpin);
        f->addRow(allChk);
        f->addRow(makeAccentButtons(d));
        if (d.exec() != QDialog::Accepted || textEdit->text().trimmed().isEmpty()) return;
        const int page = reader->canvas()->currentPage();
        applySingleOp(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("watermark_pages")},
            {QStringLiteral("pages"), targetPagesFor(page, reader->canvas()->pageCount(), allChk->isChecked())},
            {QStringLiteral("text"), textEdit->text().trimmed()},
            {QStringLiteral("fontsize"), sizeSpin->value()},
            {QStringLiteral("opacity"), opSpin->value() / 100.0},
            {QStringLiteral("angle"), angleSpin->value()},
        }, page);
    }

    void openReplaceListDialog() {
        const int page = reader->canvas()->currentPage();
        QString err;
        const QJsonArray spans = fetchSpansCached(page, &err);
        if (!err.isEmpty()) {
            warn(err);
            return;
        }
        if (spans.isEmpty()) {
            warn(trKo("편집 가능한 텍스트가 없습니다."));
            return;
        }
        QStringList labels;
        labels.reserve(spans.size());
        for (int i = 0; i < spans.size(); ++i) {
            const QJsonObject o = spans.at(i).toObject();
            labels << QStringLiteral("%1 · %2 (%3pt)")
                          .arg(i + 1)
                          .arg(o.value(QStringLiteral("text")).toString())
                          .arg(o.value(QStringLiteral("size")).toDouble(), 0, 'f', 1);
        }
        bool ok = false;
        const QString picked = QInputDialog::getItem(
            self, trKo("텍스트 수정"), trKo("원문"), labels, 0, false, &ok);
        if (!ok) return;
        const int idx = labels.indexOf(picked);
        if (idx >= 0) {
            openReplaceDialog(page, idx, spans.at(idx).toObject());
        }
    }

    void openPageOrganizer() {
        if (busy) return;
        showPageOrganizerDialog(self, currentPdf, reader->canvas()->pageCount(), darkTheme, [&]() {
            // Page organizer updates currentPdf in place; rebase snapshot history cleanly.
            const QString rebased = tmp.filePath(QStringLiteral("rev_%1.pdf").arg(++revision));
            QFile::copy(currentPdf, rebased);
            PdfBridge::instance().propagatePassword(opts.pdfPath, rebased);
            sourceCopy = rebased;
            currentPdf = rebased;
            history = QJsonArray{};
            savedOps = QJsonArray{};
            cursor = 0;
            snapshots.clear();
            snapshots.insert(0, sourceCopy);
            spanCache.clear();
            organizerBaselineDirty = true;
            dirty = true;
            QFile::remove(recoveryPath);
            QString err;
            reader->reloadEditedPdf(currentPdf, -1, &err);
            updateTitleAndState();
            self->statusBar()->showMessage(trKo("페이지 구성이 반영되었습니다. Ctrl+S로 저장하세요."), 4000);
        }, QFileInfo(opts.pdfPath).fileName(), false);
    }

    void buildUi() {
        auto* central = new QWidget(self);
        auto* layout = new QVBoxLayout(central);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(0);

        // 1. Fluent Mode InfoBar (always slim)
        modeBanner = new QFrame(central);
        modeBanner->setObjectName(QStringLiteral("editorModeBanner"));
        modeBanner->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        modeBanner->setMaximumHeight(36);
        modeBanner->setVisible(false);
        auto* bannerLayout = new QHBoxLayout(modeBanner);
        bannerLayout->setContentsMargins(12, 4, 10, 4);
        bannerLayout->setSpacing(8);
        modeBannerLabel = new QLabel(modeBanner);
        modeBannerClose = new QToolButton(modeBanner);
        modeBannerClose->setText(trKo("해제"));
        modeBannerClose->setCursor(Qt::PointingHandCursor);
        QObject::connect(modeBannerClose, &QToolButton::clicked, self, [this]() {
            reader->canvas()->setEditOverlayMode(Dx12Canvas::EditOverlayMode::None);
        });
        bannerLayout->addWidget(modeBannerLabel, 1);
        bannerLayout->addWidget(modeBannerClose);
        layout->addWidget(modeBanner, 0);

        // 2. Shared ReaderTab canvas + collapsible right object properties panel + Artboard Overview stack
        centerStack = new QStackedWidget(central);
        workspaceHost = new QWidget(centerStack);
        auto* workspaceRow = new QHBoxLayout(workspaceHost);
        workspaceRow->setContentsMargins(0, 0, 0, 0);
        workspaceRow->setSpacing(0);
        reader = new ReaderTab(opts.sceneService, opts.sidebarWidth, opts.cpuDefault,
                               darkTheme, docNight, workspaceHost);
        reader->setEmbeddedInEditor(true);
        reader->canvas()->setEditorDoubleClickTextEnabled(true);
        reader->canvas()->setDisplayCalibrations(SettingsStore().displayCalibrations());
        {
            const SettingsStore st;
            reader->setRulersVisible(st.showRulers());
            reader->setGridVisible(st.showGrid());
        }
        reader->canvas()->installEventFilter(self);
        workspaceRow->addWidget(reader, 1);

        objectPanel = new QFrame(central);
        objectPanel->setObjectName(QStringLiteral("editorObjectProperties"));
        objectPanel->setFixedWidth(250);
        objectPanel->setVisible(false);
        auto* opLayout = new QVBoxLayout(objectPanel);
        opLayout->setContentsMargins(12, 12, 12, 12);
        opLayout->setSpacing(8);
        auto* opTitle = new QLabel(trKo("<b>개체 속성</b>"), objectPanel);
        objInfoLabel = new QLabel(trKo("페이지 위의 이미지나 사각형을 선택하세요."), objectPanel);
        objInfoLabel->setWordWrap(true);
        objInfoLabel->setProperty("role", QStringLiteral("secondary"));
        objSnapCheck = new QCheckBox(trKo("자석 정렬 안내선"), objectPanel);
        objSnapCheck->setChecked(true);
        QObject::connect(objSnapCheck, &QCheckBox::toggled, self, [this](bool on) {
            reader->canvas()->setObjectSnapping(on);
            if (snapToggleAct) {
                snapToggleAct->blockSignals(true);
                snapToggleAct->setChecked(on);
                snapToggleAct->blockSignals(false);
            }
        });
        objAspectCheck = new QCheckBox(trKo("비율 잠금"), objectPanel);
        objAspectCheck->setChecked(false);
        QObject::connect(objAspectCheck, &QCheckBox::toggled, self, [this](bool on) {
            reader->canvas()->setObjectAspectLocked(on);
        });
        auto* geomForm = new QFormLayout();
        geomForm->setSpacing(6);
        const QString labels[4] = {QStringLiteral("X (mm)"), QStringLiteral("Y (mm)"),
                                   trKo("너비 (mm)"), trKo("높이 (mm)")};
        for (int i = 0; i < 4; ++i) {
            objSpins[i] = new QDoubleSpinBox(objectPanel);
            objSpins[i]->setDecimals(2);
            objSpins[i]->setRange(i >= 2 ? 1.0 : -10000.0, 10000.0);
            objSpins[i]->setKeyboardTracking(false);
            objSpins[i]->setEnabled(false);
            geomForm->addRow(labels[i], objSpins[i]);
            QObject::connect(objSpins[i], qOverload<double>(&QDoubleSpinBox::valueChanged), self, [this, i](double val) {
                if (updatingObjSpins || selectedObj.id.isEmpty()) return;
                double wMm = objSpins[2]->value();
                double hMm = objSpins[3]->value();
                if (objAspectCheck && objAspectCheck->isChecked() &&
                    selectedObj.rect.width() > 1.0 && selectedObj.rect.height() > 1.0) {
                    const double ratio = selectedObj.rect.width() / selectedObj.rect.height();
                    if (i == 2) {
                        hMm = std::max(1.0, val / ratio);
                        updatingObjSpins = true;
                        objSpins[3]->setValue(hMm);
                        updatingObjSpins = false;
                    } else if (i == 3) {
                        wMm = std::max(1.0, val * ratio);
                        updatingObjSpins = true;
                        objSpins[2]->setValue(wMm);
                        updatingObjSpins = false;
                    }
                }
                const QRectF r(objSpins[0]->value() * kMmToPt,
                               objSpins[1]->value() * kMmToPt,
                               wMm * kMmToPt,
                               hMm * kMmToPt);
                applySingleOp(QJsonObject{
                    {QStringLiteral("action"), QStringLiteral("move_object")},
                    {QStringLiteral("page"), reader->canvas()->currentPage()},
                    {QStringLiteral("id"), selectedObj.id},
                    {QStringLiteral("rect"), QJsonArray{r.left(), r.top(), r.right(), r.bottom()}},
                }, reader->canvas()->currentPage());
            });
        }
        objStyleBox = new QWidget(objectPanel);
        objStyleBox->setVisible(false);
        auto* styleForm = new QFormLayout(objStyleBox);
        styleForm->setContentsMargins(0, 4, 0, 0);
        styleForm->setSpacing(6);
        objLineWidthSpin = new QDoubleSpinBox(objStyleBox);
        objLineWidthSpin->setRange(0.25, 20.0);
        objLineWidthSpin->setSingleStep(0.25);
        objLineWidthSpin->setSuffix(QStringLiteral(" pt"));
        objLineWidthSpin->setKeyboardTracking(false);
        QObject::connect(objLineWidthSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), self, [this](double) {
            commitObjectStyle();
        });
        objStrokeColorBtn = new QPushButton(objStyleBox);
        objStrokeColorBtn->setAutoDefault(false);
        QObject::connect(objStrokeColorBtn, &QPushButton::clicked, self, [this]() {
            if (selectedObj.id.isEmpty()) return;
            const QColor c = QColorDialog::getColor(selectedObj.strokeColor, self, trKo("선 색상 선택"));
            if (!c.isValid()) return;
            selectedObj.strokeColor = c;
            updateColorSwatchButton(objStrokeColorBtn, c);
            commitObjectStyle();
        });
        objFillCheck = new QCheckBox(trKo("채우기"), objStyleBox);
        QObject::connect(objFillCheck, &QCheckBox::toggled, self, [this](bool on) {
            if (objFillColorBtn) objFillColorBtn->setEnabled(on);
            commitObjectStyle();
        });
        objFillColorBtn = new QPushButton(objStyleBox);
        objFillColorBtn->setAutoDefault(false);
        QObject::connect(objFillColorBtn, &QPushButton::clicked, self, [this]() {
            if (selectedObj.id.isEmpty()) return;
            const QColor c = QColorDialog::getColor(selectedObj.fillColor, self, trKo("채우기 색상 선택"));
            if (!c.isValid()) return;
            selectedObj.fillColor = c;
            selectedObj.hasFill = true;
            updateColorSwatchButton(objFillColorBtn, c);
            commitObjectStyle();
        });
        styleForm->addRow(trKo("선 두께"), objLineWidthSpin);
        styleForm->addRow(trKo("선 색상"), objStrokeColorBtn);
        styleForm->addRow(objFillCheck);
        styleForm->addRow(trKo("채우기 색상"), objFillColorBtn);
        auto* btnAddRect = new QPushButton(fluentIcon(QStringLiteral("rectangle")), trKo("사각형 추가"), objectPanel);
        auto* btnAddImg = new QPushButton(fluentIcon(QStringLiteral("image")), trKo("이미지 배치…"), objectPanel);
        objReplaceImgBtn = new QPushButton(fluentIcon(QStringLiteral("image_replace")), trKo("이미지 교체…"), objectPanel);
        objReplaceImgBtn->setVisible(false);
        objReplaceImgBtn->setEnabled(false);
        objDeleteBtn = new QPushButton(fluentIcon(QStringLiteral("delete")), trKo("선택 개체 삭제"), objectPanel);
        objDeleteBtn->setEnabled(false);
        QObject::connect(btnAddRect, &QPushButton::clicked, self, [this]() {
            if (addRectObjAct) addRectObjAct->trigger();
        });
        QObject::connect(btnAddImg, &QPushButton::clicked, self, [this]() {
            if (addImgObjAct) addImgObjAct->trigger();
        });
        QObject::connect(objReplaceImgBtn, &QPushButton::clicked, self, [this]() {
            if (selectedObj.id.isEmpty() || selectedObj.kind != QLatin1String("image")) return;
            replaceSelectedImageObject(reader->canvas()->currentPage(), selectedObj.id);
        });
        QObject::connect(objDeleteBtn, &QPushButton::clicked, self, [this]() {
            if (selectedObj.id.isEmpty()) return;
            applySingleOp(QJsonObject{
                {QStringLiteral("action"), QStringLiteral("delete_object")},
                {QStringLiteral("page"), reader->canvas()->currentPage()},
                {QStringLiteral("id"), selectedObj.id},
            }, reader->canvas()->currentPage());
            selectedObj = {};
            syncObjectPanel({});
        });
        opLayout->addWidget(opTitle);
        opLayout->addWidget(objInfoLabel);
        opLayout->addWidget(objSnapCheck);
        opLayout->addWidget(objAspectCheck);
        opLayout->addLayout(geomForm);
        opLayout->addWidget(objStyleBox);
        opLayout->addSpacing(6);
        opLayout->addWidget(btnAddRect);
        opLayout->addWidget(btnAddImg);
        opLayout->addWidget(objReplaceImgBtn);
        opLayout->addWidget(objDeleteBtn);
        opLayout->addStretch(1);
        workspaceRow->addWidget(objectPanel);
        centerStack->addWidget(workspaceHost);

        artboardPage = new QWidget(centerStack);
        artboardPage->setObjectName(QStringLiteral("editorArtboardOverview"));
        auto* abLayout = new QVBoxLayout(artboardPage);
        abLayout->setContentsMargins(16, 12, 16, 12);
        abLayout->setSpacing(10);
        auto* abHeader = new QHBoxLayout();
        artboardSummaryLabel = new QLabel(trKo("아트보드 전체 보기"), artboardPage);
        artboardSummaryLabel->setProperty("role", QStringLiteral("secondary"));
        auto* abBackBtn = new QPushButton(trKo("캔버스로 돌아가기"), artboardPage);
        abBackBtn->setProperty("accent", true);
        QObject::connect(abBackBtn, &QPushButton::clicked, self, [this]() {
            setArtboardOverviewVisible(false);
        });
        abHeader->addWidget(artboardSummaryLabel, 1);
        abHeader->addWidget(abBackBtn);
        abLayout->addLayout(abHeader);

        artboardList = new OrganizerGridList(artboardPage);
        artboardList->setObjectName(QStringLiteral("editorArtboardList"));
        artboardList->setViewMode(QListView::IconMode);
        artboardList->setResizeMode(QListView::Adjust);
        artboardList->setMovement(QListView::Static);
        artboardList->setSelectionMode(QAbstractItemView::SingleSelection);
        artboardList->setSpacing(14);
        artboardList->setIconSize(QSize(160, 210));
        artboardList->setGridSize(QSize(196, 252));
        artboardList->setItemDelegate(new OrganizerCardDelegate(darkTheme, artboardList));
        QObject::connect(artboardList, &QListWidget::itemClicked, self, [this](QListWidgetItem* item) {
            if (!item) return;
            const int p = item->data(Qt::UserRole).toInt();
            reader->canvas()->goToPage(p);
            setArtboardOverviewVisible(false);
        });
        abLayout->addWidget(artboardList, 1);
        centerStack->addWidget(artboardPage);
        centerStack->setCurrentWidget(workspaceHost);
        layout->addWidget(centerStack, 1);
        self->setCentralWidget(central);

        // 3. Actions
        backToReaderAct = new QAction(fluentIcon(QStringLiteral("back")), trKo("리더로 돌아가기"), self);
        backToReaderAct->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_W));
        backToReaderAct->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        QObject::connect(backToReaderAct, &QAction::triggered, self, [this]() {
            if (opts.embeddedInHost) {
                if (self->requestClose() && opts.onCloseRequested) {
                    opts.onCloseRequested();
                }
            } else {
                self->close();
            }
        });

        saveAct = new QAction(fluentIcon(QStringLiteral("save")), trKo("저장"), self);
        saveAct->setShortcut(QKeySequence::Save);
        saveAct->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        saveAct->setToolTip(trKo("원본 파일에 변경 사항 저장 (Ctrl+S)"));
        QObject::connect(saveAct, &QAction::triggered, self, [this]() { saveInPlace(); });

        saveAsAct = new QAction(fluentIcon(QStringLiteral("save")), trKo("다른 이름으로 저장..."), self);
        saveAsAct->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_S));
        saveAsAct->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        QObject::connect(saveAsAct, &QAction::triggered, self, [this]() { saveAs(); });

        undoAct = new QAction(fluentIcon(QStringLiteral("undo")), trKo("실행 취소"), self);
        undoAct->setShortcut(QKeySequence::Undo);
        undoAct->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        QObject::connect(undoAct, &QAction::triggered, self, [this]() { jumpToCursor(cursor - 1); });

        redoAct = new QAction(fluentIcon(QStringLiteral("redo")), trKo("다시 실행"), self);
        redoAct->setShortcut(QKeySequence::Redo);
        redoAct->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        QObject::connect(redoAct, &QAction::triggered, self, [this]() { jumpToCursor(cursor + 1); });

        selectToolAct = new QAction(fluentIcon(QStringLiteral("text_select")), trKo("텍스트 선택"), self);
        selectToolAct->setCheckable(true);
        QObject::connect(selectToolAct, &QAction::triggered, self, [this]() {
            reader->canvas()->setEditOverlayMode(Dx12Canvas::EditOverlayMode::None);
            reader->canvas()->setToolMode(Dx12Canvas::ToolMode::TextSelect);
            syncModeBanner(Dx12Canvas::EditOverlayMode::None);
        });

        handToolAct = new QAction(fluentIcon(QStringLiteral("hand")), trKo("손 도구"), self);
        handToolAct->setCheckable(true);
        QObject::connect(handToolAct, &QAction::triggered, self, [this]() {
            reader->canvas()->setEditOverlayMode(Dx12Canvas::EditOverlayMode::None);
            reader->canvas()->setToolMode(Dx12Canvas::ToolMode::HandPan);
            syncModeBanner(Dx12Canvas::EditOverlayMode::None);
        });

        clickTextAct = new QAction(fluentIcon(QStringLiteral("edit_text")), trKo("텍스트 수정"), self);
        clickTextAct->setCheckable(true);
        clickTextAct->setToolTip(trKo("페이지 위 글자를 클릭해 바로 수정"));
        QObject::connect(clickTextAct, &QAction::triggered, self, [this](bool on) {
            reader->canvas()->setEditOverlayMode(
                on ? Dx12Canvas::EditOverlayMode::ClickText : Dx12Canvas::EditOverlayMode::None);
        });

        addTextAct = new QAction(fluentIcon(QStringLiteral("add_text")), trKo("텍스트 추가"), self);
        addTextAct->setCheckable(true);
        addTextAct->setToolTip(trKo("원하는 위치를 클릭해 새 텍스트 추가"));
        QObject::connect(addTextAct, &QAction::triggered, self, [this](bool on) {
            reader->canvas()->setEditOverlayMode(
                on ? Dx12Canvas::EditOverlayMode::AddText : Dx12Canvas::EditOverlayMode::None);
        });

        dragCropAct = new QAction(fluentIcon(QStringLiteral("crop")), trKo("여백 자르기"), self);
        dragCropAct->setCheckable(true);
        dragCropAct->setToolTip(trKo("마우스로 영역을 드래그해 여백 자르기"));
        QObject::connect(dragCropAct, &QAction::triggered, self, [this](bool on) {
            reader->canvas()->setEditOverlayMode(
                on ? Dx12Canvas::EditOverlayMode::DragCrop : Dx12Canvas::EditOverlayMode::None);
        });

        dragRedactAct = new QAction(fluentIcon(QStringLiteral("redact")), trKo("영구 먹칠 (리댁션)"), self);
        dragRedactAct->setCheckable(true);
        dragRedactAct->setToolTip(trKo("드래그한 영역의 텍스트·이미지 픽셀을 영구 삭제하고 검게 가립니다"));
        QObject::connect(dragRedactAct, &QAction::triggered, self, [this](bool on) {
            reader->canvas()->setEditOverlayMode(
                on ? Dx12Canvas::EditOverlayMode::DragRedact : Dx12Canvas::EditOverlayMode::None);
        });

        arrangeObjAct = new QAction(fluentIcon(QStringLiteral("object_select")), trKo("개체 배치"), self);
        arrangeObjAct->setCheckable(true);
        arrangeObjAct->setToolTip(trKo("기존 PDF 이미지·추가한 개체 선택, 이동, 크기 조절 및 자석 정렬"));
        QObject::connect(arrangeObjAct, &QAction::triggered, self, [this](bool on) {
            reader->canvas()->setEditOverlayMode(
                on ? Dx12Canvas::EditOverlayMode::ArrangeObjects : Dx12Canvas::EditOverlayMode::None);
        });

        addRectObjAct = new QAction(fluentIcon(QStringLiteral("rectangle")), trKo("사각형 추가"), self);
        QObject::connect(addRectObjAct, &QAction::triggered, self, [this]() {
            const int page = reader->canvas()->currentPage();
            const QSizeF ps = reader->canvas()->pageSize(page);
            const double w = 140.0, h = 90.0;
            const double x = std::max(24.0, (ps.width() - w) * 0.5);
            const double y = std::max(24.0, (ps.height() - h) * 0.5);
            const QString id = QStringLiteral("rect-%1").arg(++revision);
            selectedObj.id = id;
            applySingleOp(QJsonObject{
                {QStringLiteral("action"), QStringLiteral("add_rect")},
                {QStringLiteral("page"), page},
                {QStringLiteral("id"), id},
                {QStringLiteral("rect"), QJsonArray{x, y, x + w, y + h}},
                {QStringLiteral("stroke"), QJsonArray{0.15, 0.39, 0.92}},
                {QStringLiteral("line_width"), 1.5},
            }, page);
            reader->canvas()->setEditOverlayMode(Dx12Canvas::EditOverlayMode::ArrangeObjects);
            refreshEditorObjects();
        });

        addImgObjAct = new QAction(fluentIcon(QStringLiteral("image")), trKo("이미지 배치…"), self);
        QObject::connect(addImgObjAct, &QAction::triggered, self, [this]() {
            const QString fp = QFileDialog::getOpenFileName(
                self, trKo("배치할 이미지 선택"), QString(),
                trKo("이미지 파일 (*.png *.jpg *.jpeg *.bmp *.webp);;모든 파일 (*.*)"));
            if (fp.isEmpty()) return;
            QImage img(fp);
            if (img.isNull()) { warn(trKo("이미지를 열 수 없습니다.")); return; }
            QByteArray pngBytes;
            QBuffer buf(&pngBytes);
            buf.open(QIODevice::WriteOnly);
            img.save(&buf, "PNG");
            const int page = reader->canvas()->currentPage();
            const QSizeF ps = reader->canvas()->pageSize(page);
            const double aspect = static_cast<double>(img.width()) / std::max(1, img.height());
            const double w = std::min(220.0, ps.width() * 0.5);
            const double h = w / std::max(0.1, aspect);
            const double x = std::max(24.0, (ps.width() - w) * 0.5);
            const double y = std::max(24.0, (ps.height() - h) * 0.5);
            const QString id = QStringLiteral("img-%1").arg(++revision);
            selectedObj.id = id;
            applySingleOp(QJsonObject{
                {QStringLiteral("action"), QStringLiteral("add_image_object")},
                {QStringLiteral("page"), page},
                {QStringLiteral("id"), id},
                {QStringLiteral("rect"), QJsonArray{x, y, x + w, y + h}},
                {QStringLiteral("image_base64"), QString::fromLatin1(pngBytes.toBase64())},
            }, page);
            reader->canvas()->setEditOverlayMode(Dx12Canvas::EditOverlayMode::ArrangeObjects);
            refreshEditorObjects();
        });

        snapToggleAct = new QAction(fluentIcon(QStringLiteral("magnet")), trKo("자석 정렬"), self);
        snapToggleAct->setCheckable(true);
        snapToggleAct->setChecked(true);
        QObject::connect(snapToggleAct, &QAction::toggled, self, [this](bool on) {
            reader->canvas()->setObjectSnapping(on);
            if (objSnapCheck) {
                objSnapCheck->blockSignals(true);
                objSnapCheck->setChecked(on);
                objSnapCheck->blockSignals(false);
            }
        });

        stampAct = new QAction(fluentIcon(QStringLiteral("signature")), trKo("서명/도장"), self);
        stampAct->setCheckable(true);
        stampAct->setToolTip(trKo("서명 또는 도장을 그려서 배치하거나 이미지로 삽입"));
        QObject::connect(stampAct, &QAction::triggered, self, [this](bool on) {
            if (!on) {
                reader->canvas()->setEditOverlayMode(Dx12Canvas::EditOverlayMode::None);
                return;
            }
            stampAct->setChecked(false);
            SignatureResult res;
            if (!showSignatureDialog(self, darkTheme, &res)) return;
            pendingStamp = res;
            hasPendingStamp = true;
            reader->canvas()->setStampPreview(res.image, res.opacity);
            reader->canvas()->setEditOverlayMode(Dx12Canvas::EditOverlayMode::PlaceStamp);
        });

        pageOrganizerAct = new QAction(fluentIcon(QStringLiteral("pages")), trKo("페이지 구성"), self);
        QObject::connect(pageOrganizerAct, &QAction::triggered, self, [this]() { openPageOrganizer(); });

        canvasBleedAct = new QAction(fluentIcon(QStringLiteral("canvas_size")), trKo("캔버스 크기 / 도련..."), self);
        QObject::connect(canvasBleedAct, &QAction::triggered, self, [this]() { openCanvasBleedDialog(); });

        bindingGuidesAct = new QAction(fluentIcon(QStringLiteral("guides")), trKo("제본 / 접지 안내선..."), self);
        QObject::connect(bindingGuidesAct, &QAction::triggered, self, [this]() { openBindingGuidesDialog(); });

        watermarkAct = new QAction(fluentIcon(QStringLiteral("watermark")), trKo("워터마크 추가..."), self);
        QObject::connect(watermarkAct, &QAction::triggered, self, [this]() { openWatermarkDialog(); });

        fullOcrAct = new QAction(fluentIcon(QStringLiteral("ocr")), trKo("문서 OCR..."), self);
        QObject::connect(fullOcrAct, &QAction::triggered, self, [this]() {
            showFullOcrDialog(self, currentPdf, reader->canvas()->pageCount(), reader->canvas()->currentPage(),
                              [this](const QJsonArray& ocrOps) {
                                  if (ocrOps.isEmpty()) return;
                                  if (ocrOps.size() == 1) {
                                      applySingleOp(ocrOps.first().toObject(), reader->canvas()->currentPage());
                                  } else {
                                      applySingleOp(QJsonObject{
                                          {QStringLiteral("action"), QStringLiteral("batch")},
                                          {QStringLiteral("operations"), ocrOps},
                                      }, reader->canvas()->currentPage());
                                  }
                              },
                              QFileInfo(opts.pdfPath).fileName());
        });

        sidebarAct = new QAction(fluentIcon(QStringLiteral("sidebar_left")), trKo("왼쪽 패널"), self);
        sidebarAct->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_B));
        sidebarAct->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        sidebarAct->setCheckable(true);
        sidebarAct->setChecked(reader->isSidebarVisible());
        QObject::connect(sidebarAct, &QAction::triggered, self, [this](bool on) {
            reader->setSidebarVisible(on);
        });

        artboardViewAct = new QAction(fluentIcon(QStringLiteral("pages")), trKo("아트보드 전체 보기"), self);
        artboardViewAct->setObjectName(QStringLiteral("artboardOverviewAction"));
        artboardViewAct->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_G));
        artboardViewAct->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        artboardViewAct->setCheckable(true);
        QObject::connect(artboardViewAct, &QAction::toggled, self, [this](bool on) {
            setArtboardOverviewVisible(on);
        });

        rulersAct = new QAction(fluentIcon(QStringLiteral("ruler")), trKo("실제 크기 눈금자 (mm)"), self);
        rulersAct->setObjectName(QStringLiteral("editorRulersToggleAction"));
        rulersAct->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_R));
        rulersAct->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        rulersAct->setToolTip(trKo("실제 크기 눈금자 (mm) (Ctrl+R)"));
        rulersAct->setCheckable(true);
        rulersAct->setChecked(SettingsStore().showRulers());
        QObject::connect(rulersAct, &QAction::toggled, self, [this](bool on) {
            if (reader) reader->setRulersVisible(on);
        });

        gridAct = new QAction(fluentIcon(QStringLiteral("grid")), trKo("실제 크기 눈금선 (mm)"), self);
        gridAct->setObjectName(QStringLiteral("editorGridToggleAction"));
        gridAct->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Apostrophe));
        gridAct->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        gridAct->setToolTip(trKo("실제 크기 눈금선 (mm) (Ctrl+')"));
        gridAct->setCheckable(true);
        gridAct->setChecked(SettingsStore().showGrid());
        QObject::connect(gridAct, &QAction::toggled, self, [this](bool on) {
            if (reader) reader->setGridVisible(on);
        });

        zoomInAct = new QAction(fluentIcon(QStringLiteral("zoom_in")), trKo("확대"), self);
        zoomInAct->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Equal));
        zoomInAct->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        QObject::connect(zoomInAct, &QAction::triggered, self, [this]() {
            reader->canvas()->setZoom(std::clamp(reader->canvas()->zoom() * 1.15, 0.25, 32.0));
        });

        zoomOutAct = new QAction(fluentIcon(QStringLiteral("zoom_out")), trKo("축소"), self);
        zoomOutAct->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Minus));
        zoomOutAct->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        QObject::connect(zoomOutAct, &QAction::triggered, self, [this]() {
            reader->canvas()->setZoom(std::clamp(reader->canvas()->zoom() / 1.15, 0.25, 32.0));
        });

        fitWidthAct = new QAction(fluentIcon(QStringLiteral("fit_width")), trKo("폭 맞춤"), self);
        fitWidthAct->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_0));
        fitWidthAct->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        QObject::connect(fitWidthAct, &QAction::triggered, self, [this]() { reader->canvas()->fitWidth(); });

        fitPageAct = new QAction(fluentIcon(QStringLiteral("fit_page")), trKo("쪽 맞춤"), self);
        fitPageAct->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_9));
        fitPageAct->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        QObject::connect(fitPageAct, &QAction::triggered, self, [this]() { reader->canvas()->fitPage(); });

        actualSizeAct = new QAction(fluentIcon(QStringLiteral("actual_size")), trKo("실제 크기 (100%)"), self);
        actualSizeAct->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_1));
        actualSizeAct->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        QObject::connect(actualSizeAct, &QAction::triggered, self, [this]() { reader->canvas()->actualSize(); });

        rotateCcwAct = new QAction(fluentIcon(QStringLiteral("rotate_ccw")), trKo("왼쪽으로 보기 회전"), self);
        rotateCcwAct->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_BracketLeft));
        rotateCcwAct->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        QObject::connect(rotateCcwAct, &QAction::triggered, self, [this]() { reader->canvas()->rotateViewCcw(); });

        rotateCwAct = new QAction(fluentIcon(QStringLiteral("rotate_cw")), trKo("오른쪽으로 보기 회전"), self);
        rotateCwAct->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_BracketRight));
        rotateCwAct->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        QObject::connect(rotateCwAct, &QAction::triggered, self, [this]() { reader->canvas()->rotateViewCw(); });

        // 4. Fluent MenuBar
        auto* fileMenu = self->menuBar()->addMenu(trKo("파일(&F)"));
        fileMenu->addAction(saveAct);
        fileMenu->addAction(saveAsAct);
        fileMenu->addSeparator();
        fileMenu->addAction(backToReaderAct);

        auto* editMenu = self->menuBar()->addMenu(trKo("편집(&E)"));
        editMenu->addAction(undoAct);
        editMenu->addAction(redoAct);
        editMenu->addSeparator();
        editMenu->addAction(selectToolAct);
        editMenu->addAction(handToolAct);
        editMenu->addSeparator();
        editMenu->addAction(clickTextAct);
        editMenu->addAction(addTextAct);
        editMenu->addAction(dragCropAct);
        editMenu->addAction(dragRedactAct);
        editMenu->addAction(arrangeObjAct);
        editMenu->addAction(addRectObjAct);
        editMenu->addAction(addImgObjAct);
        editMenu->addAction(snapToggleAct);
        editMenu->addAction(stampAct);

        auto* toolsMenu = self->menuBar()->addMenu(trKo("도구(&T)"));
        toolsMenu->addAction(pageOrganizerAct);
        toolsMenu->addSeparator();
        toolsMenu->addAction(canvasBleedAct);
        toolsMenu->addAction(bindingGuidesAct);
        toolsMenu->addAction(watermarkAct);
        toolsMenu->addSeparator();
        toolsMenu->addAction(fullOcrAct);

        auto* viewMenu = self->menuBar()->addMenu(trKo("보기(&V)"));
        viewMenu->addAction(sidebarAct);
        viewMenu->addAction(artboardViewAct);
        viewMenu->addSeparator();
        viewMenu->addAction(rulersAct);
        viewMenu->addAction(gridAct);
        viewMenu->addSeparator();
        viewMenu->addAction(zoomInAct);
        viewMenu->addAction(zoomOutAct);
        viewMenu->addAction(fitWidthAct);
        viewMenu->addAction(fitPageAct);
        viewMenu->addAction(actualSizeAct);
        viewMenu->addSeparator();
        viewMenu->addAction(rotateCcwAct);
        viewMenu->addAction(rotateCwAct);

        // 5. Fluent CommandBar (icon-only consistency matching reader; unified crisp chevron arrows)
        commandBar = new QToolBar(trKo("편집 도구"), self);
        commandBar->setObjectName(QStringLiteral("command_bar"));
        commandBar->setMovable(false);
        commandBar->setFloatable(false);
        commandBar->setIconSize(QSize(20, 20));
        commandBar->setToolButtonStyle(Qt::ToolButtonIconOnly);
        self->addToolBar(Qt::TopToolBarArea, commandBar);

        auto makeIconWithChevron = [](const QString& iconName, const QColor& color) {
            QPixmap pm(34, 20);
            pm.fill(Qt::transparent);
            QPainter p(&pm);
            fluentIcon(iconName, color, 18).paint(&p, 0, 1, 18, 18);
            fluentIcon(QStringLiteral("chevron_down"), color, 10).paint(&p, 22, 5, 10, 10);
            return QIcon(pm);
        };

        auto* backBtn = new QToolButton(commandBar);
        backBtn->setObjectName(QStringLiteral("backToReaderButton"));
        backBtn->setDefaultAction(backToReaderAct);
        backBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        backBtn->setIconSize(QSize(16, 16));
        backBtn->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        commandBar->addWidget(backBtn);
        commandBar->addSeparator();

        commandBar->addAction(saveAct);
        saveMoreBtn = new QToolButton(commandBar);
        saveMoreBtn->setProperty("chevronOnly", true);
        saveMoreBtn->setIcon(fluentIcon(QStringLiteral("chevron_down"),
                                        darkTheme ? QColor("#ececec") : QColor("#2b2b2b"), 10));
        saveMoreBtn->setIconSize(QSize(10, 10));
        saveMoreBtn->setToolTip(trKo("다른 이름으로 저장 / 옵션 저장"));
        saveMoreBtn->setPopupMode(QToolButton::InstantPopup);
        auto* saveMenu = new QMenu(saveMoreBtn);
        saveMenu->addAction(saveAsAct);
        saveMoreBtn->setMenu(saveMenu);
        commandBar->addWidget(saveMoreBtn);
        commandBar->addSeparator();

        commandBar->addAction(undoAct);
        commandBar->addAction(redoAct);
        commandBar->addSeparator();

        commandBar->addAction(selectToolAct);
        commandBar->addAction(handToolAct);
        commandBar->addSeparator();

        commandBar->addAction(clickTextAct);
        commandBar->addAction(addTextAct);
        commandBar->addAction(dragCropAct);
        commandBar->addAction(dragRedactAct);
        commandBar->addAction(arrangeObjAct);
        commandBar->addAction(stampAct);
        commandBar->addSeparator();

        commandBar->addAction(pageOrganizerAct);

        toolsBtn = new QToolButton(commandBar);
        toolsBtn->setProperty("iconChevron", true);
        toolsBtn->setIcon(makeIconWithChevron(QStringLiteral("tools"),
                                              darkTheme ? QColor("#ececec") : QColor("#2b2b2b")));
        toolsBtn->setIconSize(QSize(34, 20));
        toolsBtn->setToolTip(trKo("문서 도구"));
        toolsBtn->setAccessibleName(trKo("문서 도구"));
        toolsBtn->setPopupMode(QToolButton::InstantPopup);
        toolsBtn->setMenu(toolsMenu);
        commandBar->addWidget(toolsBtn);
        commandBar->addSeparator();

        commandBar->addAction(sidebarAct);
        commandBar->addAction(artboardViewAct);
        commandBar->addAction(rulersAct);
        commandBar->addAction(gridAct);
        commandBar->addAction(zoomInAct);
        commandBar->addAction(zoomOutAct);
        commandBar->addAction(fitWidthAct);
        commandBar->addAction(fitPageAct);
        commandBar->addAction(rotateCcwAct);
        commandBar->addAction(rotateCwAct);

        // 6. Fluent StatusBar (matching reader page jump & zoom box!)
        dirtyStatusLabel = new QLabel(trKo("저장됨"), self);
        dirtyStatusLabel->setProperty("role", QStringLiteral("secondary"));
        dirtyStatusLabel->setContentsMargins(6, 0, 8, 0);
        self->statusBar()->addWidget(dirtyStatusLabel);

        renderDiagLabel = new QLabel(self);
        renderDiagLabel->setProperty("role", QStringLiteral("secondary"));
        renderDiagLabel->setVisible(false);

        pageJumpBox = new QWidget(self);
        auto* pageJumpLayout = new QHBoxLayout(pageJumpBox);
        pageJumpLayout->setContentsMargins(2, 0, 2, 0);
        pageJumpLayout->setSpacing(2);
        pageJumpEdit = new QLineEdit(pageJumpBox);
        pageJumpValidator = new QIntValidator(1, 999999, self);
        pageJumpEdit->setValidator(pageJumpValidator);
        pageJumpEdit->setFixedSize(48, 22);
        pageJumpEdit->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        pageJumpEdit->setToolTip(trKo("페이지 번호를 입력하고 Enter를 누르면 이동합니다"));
        pageJumpEdit->installEventFilter(self);
        QObject::connect(pageJumpEdit, &QLineEdit::returnPressed, self, [this]() {
            const int count = reader->canvas()->pageCount();
            bool ok = false;
            const int parsed = pageJumpEdit->text().trimmed().toInt(&ok);
            if (!ok || count <= 0) {
                updateTitleAndState();
                reader->canvas()->setFocus(Qt::OtherFocusReason);
                return;
            }
            const int clamped = std::clamp(parsed, 1, count);
            reader->canvas()->goToPage(clamped - 1);
            pageJumpEdit->setText(QString::number(clamped));
            reader->canvas()->setFocus(Qt::OtherFocusReason);
        });
        pageTotalLabel = new QLabel(QString(), pageJumpBox);
        pageJumpLayout->addWidget(pageJumpEdit);
        pageJumpLayout->addWidget(pageTotalLabel);

        zoomBox = new QWidget(self);
        zoomBox->setObjectName(QStringLiteral("statusZoomBox"));
        auto* zoomLayout = new QHBoxLayout(zoomBox);
        zoomLayout->setContentsMargins(0, 0, 0, 0);
        zoomLayout->setSpacing(2);

        zoomStepOutBtn = new QToolButton(zoomBox);
        zoomStepOutBtn->setIcon(fluentIcon(QStringLiteral("minus"), QColor(), 12));
        zoomStepOutBtn->setIconSize(QSize(12, 12));
        zoomStepOutBtn->setAutoRepeat(true);
        zoomStepOutBtn->setFixedSize(22, 22);
        zoomStepOutBtn->setCursor(Qt::PointingHandCursor);
        zoomStepOutBtn->setToolTip(trKo("축소 (-1%)"));

        zoomSpin = new QSpinBox(zoomBox);
        zoomSpin->setRange(25, 3200);
        zoomSpin->setSingleStep(1);
        zoomSpin->setSuffix(QStringLiteral("%"));
        zoomSpin->setButtonSymbols(QAbstractSpinBox::NoButtons);
        zoomSpin->setAlignment(Qt::AlignCenter);
        zoomSpin->setKeyboardTracking(false);
        zoomSpin->setFixedSize(56, 22);
        zoomSpin->setValue(100);
        QObject::connect(zoomSpin, qOverload<int>(&QSpinBox::valueChanged), self, [this](int val) {
            reader->canvas()->setZoom(static_cast<double>(val) / 100.0);
            reader->canvas()->setFocus(Qt::OtherFocusReason);
        });

        zoomStepInBtn = new QToolButton(zoomBox);
        zoomStepInBtn->setIcon(fluentIcon(QStringLiteral("plus"), QColor(), 12));
        zoomStepInBtn->setIconSize(QSize(12, 12));
        zoomStepInBtn->setAutoRepeat(true);
        zoomStepInBtn->setFixedSize(22, 22);
        zoomStepInBtn->setCursor(Qt::PointingHandCursor);
        zoomStepInBtn->setToolTip(trKo("확대 (+1%)"));

        QObject::connect(zoomStepOutBtn, &QToolButton::clicked, zoomSpin, &QSpinBox::stepDown);
        QObject::connect(zoomStepInBtn, &QToolButton::clicked, zoomSpin, &QSpinBox::stepUp);

        zoomLayout->addWidget(zoomStepOutBtn);
        zoomLayout->addWidget(zoomSpin);
        zoomLayout->addWidget(zoomStepInBtn);

        self->statusBar()->addPermanentWidget(renderDiagLabel);
        self->statusBar()->addPermanentWidget(pageJumpBox);
        self->statusBar()->addPermanentWidget(zoomBox);

        // 7. Canvas signals
        QObject::connect(reader->canvas(), &Dx12Canvas::editOverlayModeChanged, self,
                         [this](Dx12Canvas::EditOverlayMode mode) {
                             if (inlineActive) cancelInlineTextSession();
                             syncModeBanner(mode);
                         });
        QObject::connect(reader->canvas(), &Dx12Canvas::editClickTextRequested, self,
                         [this](int page, const QPointF& pt) {
                             hitTestAndEditTextAt(page, pt, true);
                         });
        QObject::connect(reader->canvas(), &Dx12Canvas::editDoubleClickTextRequested, self,
                         [this](int page, const QPointF& pt) {
                             hitTestAndEditTextAt(page, pt, false);
                         });
        QObject::connect(reader->canvas(), &Dx12Canvas::editAddTextRequested, self,
                         [this](int page, const QPointF& pt) {
                             openInlineTextSession(page, pt, QRectF(pt.x(), pt.y() - 12.0, 160.0, 18.0),
                                                   -1, QString(), 12.0, false);
                         });
        QObject::connect(reader->canvas(), &Dx12Canvas::objectSelected, self,
                         [this](int, const Dx12Canvas::CanvasEditorObject& obj) { syncObjectPanel(obj); });
        QObject::connect(reader->canvas(), &Dx12Canvas::objectGeometryCommitted, self,
                         [this](int page, const QString& id, const QRectF& rect) {
                             applySingleOp(QJsonObject{
                                 {QStringLiteral("action"), QStringLiteral("move_object")},
                                 {QStringLiteral("page"), page},
                                 {QStringLiteral("id"), id},
                                 {QStringLiteral("rect"), QJsonArray{rect.left(), rect.top(), rect.right(), rect.bottom()}},
                             }, -1);
                         });
        QObject::connect(reader->canvas(), &Dx12Canvas::objectDeleteRequested, self,
                         [this](int page, const QString& id) {
                             applySingleOp(QJsonObject{
                                 {QStringLiteral("action"), QStringLiteral("delete_object")},
                                 {QStringLiteral("page"), page},
                                 {QStringLiteral("id"), id},
                             }, page);
                             selectedObj = {};
                             syncObjectPanel({});
                         });
        QObject::connect(reader->canvas(), &Dx12Canvas::objectReplaceImageRequested, self,
                         [this](int page, const QString& id) {
                             replaceSelectedImageObject(page, id);
                         });
        QObject::connect(reader->canvas(), &Dx12Canvas::editRedactRectSelected, self,
                         [this](int page, const QRectF& rect) {
                             applySingleOp(QJsonObject{
                                 {QStringLiteral("action"), QStringLiteral("redact_rect")},
                                 {QStringLiteral("page"), page},
                                 {QStringLiteral("rect"), QJsonArray{
                                     rect.left(), rect.top(), rect.right(), rect.bottom()}},
                             }, -1);
                             self->statusBar()->showMessage(
                                 trKo("영구 먹칠이 적용되었습니다. 저장(Ctrl+S) 전까지 Ctrl+Z로 취소할 수 있습니다."), 4000);
                         });
        QObject::connect(reader->canvas(), &Dx12Canvas::editCropRectSelected, self,
                         [this](int page, const QRectF& norm) {
                             reader->canvas()->setEditOverlayMode(Dx12Canvas::EditOverlayMode::None);
                             openCropDialog(page,
                                            norm.left() * 100.0,
                                            norm.top() * 100.0,
                                            (1.0 - norm.right()) * 100.0,
                                            (1.0 - norm.bottom()) * 100.0);
                         });
        QObject::connect(reader->canvas(), &Dx12Canvas::stampRectSelected, self,
                         [this](int page, const QRectF& rect) {
                             if (!hasPendingStamp) return;
                             const SignatureResult stamp = pendingStamp;
                             hasPendingStamp = false;
                             reader->canvas()->clearStampPreview();
                             syncModeBanner(Dx12Canvas::EditOverlayMode::None);
                             if (stamp.image.isNull()) return;
                             QByteArray pngBytes;
                             QBuffer buf(&pngBytes);
                             buf.open(QIODevice::WriteOnly);
                             if (!stamp.image.save(&buf, "PNG")) return;
                             applySingleOp(QJsonObject{
                                 {QStringLiteral("action"), QStringLiteral("stamp_image")},
                                 {QStringLiteral("page"), page},
                                 {QStringLiteral("rect"), QJsonArray{rect.left(), rect.top(), rect.right(), rect.bottom()}},
                                 {QStringLiteral("image_base64"), QString::fromLatin1(pngBytes.toBase64())},
                                 {QStringLiteral("opacity"), stamp.opacity},
                             }, page);
                         });
        QObject::connect(reader->canvas(), &Dx12Canvas::formWidgetClicked, self,
                         [this](const PdfFormWidget& widget, const QRect& globalRect) {
                             if (widget.readonly) return;
                             if (widget.type == QLatin1String("checkbox")) {
                                 applySingleOp(QJsonObject{
                                     {QStringLiteral("action"), QStringLiteral("set_form_field")},
                                     {QStringLiteral("page"), widget.pageIndex},
                                     {QStringLiteral("xref"), widget.xref},
                                     {QStringLiteral("name"), widget.name},
                                     {QStringLiteral("toggle"), true},
                                 }, widget.pageIndex);
                             } else if (widget.type == QLatin1String("radio")) {
                                 applySingleOp(QJsonObject{
                                     {QStringLiteral("action"), QStringLiteral("set_form_field")},
                                     {QStringLiteral("page"), widget.pageIndex},
                                     {QStringLiteral("xref"), widget.xref},
                                     {QStringLiteral("name"), widget.name},
                                     {QStringLiteral("checked"), true},
                                 }, widget.pageIndex);
                             } else if (widget.type == QLatin1String("signature")) {
                                 SignatureResult res;
                                 if (!showSignatureDialog(self, darkTheme, &res)) return;
                                 QByteArray pngBytes;
                                 QBuffer buf(&pngBytes);
                                 buf.open(QIODevice::WriteOnly);
                                 if (!res.image.save(&buf, "PNG")) return;
                                 applySingleOp(QJsonObject{
                                     {QStringLiteral("action"), QStringLiteral("stamp_image")},
                                     {QStringLiteral("page"), widget.pageIndex},
                                     {QStringLiteral("rect"), QJsonArray{widget.rect.left(), widget.rect.top(), widget.rect.right(), widget.rect.bottom()}},
                                     {QStringLiteral("image_base64"), QString::fromLatin1(pngBytes.toBase64())},
                                     {QStringLiteral("opacity"), res.opacity},
                                 }, widget.pageIndex);
                             } else if (widget.type == QLatin1String("text") ||
                                        widget.type == QLatin1String("combobox") ||
                                        widget.type == QLatin1String("listbox")) {
                                 showFormFieldPopup(
                                     self, widget, globalRect, darkTheme,
                                     [this, widget](const QJsonObject& op) {
                                         applySingleOp(op, widget.pageIndex);
                                     });
                             }
                         });
        QObject::connect(reader->canvas(), &Dx12Canvas::pageChanged, self, [this](int) {
            updateTitleAndState();
            if (inlineActive) cancelInlineTextSession();
            if (reader->canvas()->editOverlayMode() == Dx12Canvas::EditOverlayMode::ArrangeObjects) {
                refreshEditorObjects();
            }
        });
        QObject::connect(reader->canvas(), &Dx12Canvas::zoomChanged, self, [this](double) {
            if (inlineActive) cancelInlineTextSession();
            updateTitleAndState();
        });
        QObject::connect(reader->canvas(), &Dx12Canvas::statusMessage, self, [this](const QString& msg) {
            self->statusBar()->showMessage(msg, 3000);
        });
        QObject::connect(reader->canvas(), &Dx12Canvas::toolModeChanged, self, [this](Dx12Canvas::ToolMode) {
            syncModeBanner(reader->canvas()->editOverlayMode());
        });

        auto* escShortcut = new QShortcut(QKeySequence(Qt::Key_Escape), self);
        escShortcut->setContext(Qt::WidgetWithChildrenShortcut);
        QObject::connect(escShortcut, &QShortcut::activated, self, [this]() {
            if (inlineActive) {
                cancelInlineTextSession();
                return;
            }
            if (pageJumpEdit && pageJumpEdit->hasFocus()) {
                updateTitleAndState();
                reader->canvas()->setFocus(Qt::OtherFocusReason);
                return;
            }
            if (reader->canvas()->editOverlayMode() != Dx12Canvas::EditOverlayMode::None) {
                reader->canvas()->setEditOverlayMode(Dx12Canvas::EditOverlayMode::None);
            } else {
                reader->canvas()->clearSelection();
            }
        });
    }
};

EditorWindow::EditorWindow(EditorLaunchOptions options, QWidget* parent)
    : QMainWindow(parent)
    , d_(std::make_unique<Impl>())
    , sourcePath_(options.pdfPath) {
    if (options.embeddedInHost) {
        setWindowFlags(Qt::Widget);
    } else {
        setAttribute(Qt::WA_DeleteOnClose, true);
    }
    d_->self = this;
    d_->opts = std::move(options);
    d_->darkTheme = d_->opts.darkTheme;
    d_->docNight = d_->opts.docNight;
    d_->recoveryPath = editorRecoveryPathFor(sourcePath_);

    d_->buildUi();
    setWindowIcon(QApplication::windowIcon());

    if (!d_->tmp.isValid()) {
        d_->warn(trKo("작업 임시 폴더를 만들 수 없습니다."));
        return;
    }
    d_->sourceCopy = d_->tmp.filePath(QStringLiteral("original.pdf"));
    if (!QFile::copy(sourcePath_, d_->sourceCopy)) {
        d_->warn(trKo("작업 복사본을 만들 수 없습니다."));
        return;
    }
    PdfBridge::instance().propagatePassword(sourcePath_, d_->sourceCopy);
    d_->currentPdf = d_->sourceCopy;
    d_->snapshots.insert(0, d_->sourceCopy);

    QString openErr;
    if (!d_->reader->openPath(d_->sourceCopy, &openErr)) {
        d_->warn(openErr);
        return;
    }
    if (d_->opts.initialView.valid) {
        d_->reader->applyViewState(d_->opts.initialView);
    }
    d_->syncModeBanner(Dx12Canvas::EditOverlayMode::None);
    d_->updateTitleAndState();
}

EditorWindow::~EditorWindow() = default;

bool EditorWindow::isDirty() const {
    return d_ && d_->dirty;
}

void EditorWindow::applyTheme(bool dark, bool docNight) {
    d_->darkTheme = dark;
    d_->docNight = docNight;
    if (!d_->opts.embeddedInHost) {
        applyWindowDarkTitleBar(this, dark);
    }
    const QColor ic = dark ? QColor("#ececec") : QColor("#2b2b2b");
    if (d_->saveMoreBtn) {
        d_->saveMoreBtn->setIcon(fluentIcon(QStringLiteral("chevron_down"), ic, 10));
    }
    if (d_->toolsBtn) {
        QPixmap pm(34, 20);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        fluentIcon(QStringLiteral("tools"), ic, 18).paint(&p, 0, 1, 18, 18);
        fluentIcon(QStringLiteral("chevron_down"), ic, 10).paint(&p, 22, 5, 10, 10);
        d_->toolsBtn->setIcon(QIcon(pm));
    }
    if (d_->reader) {
        d_->reader->applyTheme(dark, docNight);
    }
}

void EditorWindow::setCpuMode(bool cpu) {
    if (d_ && d_->reader && d_->reader->canvas()) {
        d_->reader->canvas()->setCpuMode(cpu);
    }
}

void EditorWindow::setDisplayCalibrations(const QHash<QString, DisplayCalibration>& map) {
    if (d_ && d_->reader && d_->reader->canvas()) {
        d_->reader->canvas()->setDisplayCalibrations(map);
    }
}

void EditorWindow::setRulersVisible(bool visible) {
    if (!d_) return;
    if (d_->rulersAct) {
        d_->rulersAct->blockSignals(true);
        d_->rulersAct->setChecked(visible);
        d_->rulersAct->blockSignals(false);
    }
    if (d_->reader) d_->reader->setRulersVisible(visible);
}

void EditorWindow::setGridVisible(bool visible) {
    if (!d_) return;
    if (d_->gridAct) {
        d_->gridAct->blockSignals(true);
        d_->gridAct->setChecked(visible);
        d_->gridAct->blockSignals(false);
    }
    if (d_->reader) d_->reader->setGridVisible(visible);
}

void EditorWindow::showEvent(QShowEvent* event) {
    QMainWindow::showEvent(event);
    if (!d_->opts.embeddedInHost) {
        applyWindows11RoundedCorners(this);
        applyWindowDarkTitleBar(this, d_->darkTheme);
    }

    if (!d_->initialShown) {
        d_->initialShown = true;
        QTimer::singleShot(0, this, [this]() {
            if (!d_ || !QFile::exists(d_->recoveryPath)) return;
            QFile rf(d_->recoveryPath);
            if (!rf.open(QIODevice::ReadOnly)) return;
            const QJsonObject rec = QJsonDocument::fromJson(rf.readAll()).object();
            const QJsonArray recOps = rec.value(QStringLiteral("operations")).toArray();
            if (recOps.isEmpty()) return;
            QMessageBox box(this);
            box.setIcon(QMessageBox::Question);
            box.setWindowTitle(trKo("편집본 복구"));
            box.setText(trKo("이 문서의 저장되지 않은 이전 편집 기록(%1건)을 복구할까요?").arg(recOps.size()));
            QPushButton* restoreBtn = box.addButton(trKo("복구"), QMessageBox::AcceptRole);
            box.addButton(trKo("건너뛰기"), QMessageBox::RejectRole);
            box.setDefaultButton(restoreBtn);
            box.exec();
            if (box.clickedButton() == restoreBtn) {
                d_->applyBatchFromSource(recOps, 0, true);
            } else {
                QFile::remove(d_->recoveryPath);
            }
        });
    }
}

bool EditorWindow::requestClose(bool deferCleanup) {
    if (!d_) return true;
    if (d_->busy) return false;
    if (d_->inlineActive) d_->commitInlineTextSession();
    if (d_->dirty) {
        QMessageBox box(this);
        box.setIcon(QMessageBox::Question);
        box.setWindowTitle(trKo("PDF 편집"));
        box.setText(trKo("저장하지 않은 변경 사항이 있습니다.\n문서에 적용하고 편집을 닫을까요?"));
        QPushButton* applyBtn = box.addButton(trKo("적용"), QMessageBox::AcceptRole);
        QPushButton* discardBtn = box.addButton(trKo("미적용"), QMessageBox::DestructiveRole);
        QPushButton* cancelBtn = box.addButton(trKo("취소"), QMessageBox::RejectRole);
        box.setDefaultButton(applyBtn);
        box.setEscapeButton(cancelBtn);
        box.exec();
        if (box.clickedButton() == applyBtn) {
            if (!d_->saveInPlace()) return false;
        } else if (box.clickedButton() != discardBtn) {
            return false;
        }
    }
    if (!deferCleanup) {
        finalizeClose();
    }
    return true;
}

void EditorWindow::finalizeClose() {
    if (!d_) return;
    d_->artboardToken->fetch_add(1, std::memory_order_relaxed);
    if (!d_->recoveryPath.isEmpty()) {
        QFile::remove(d_->recoveryPath);
    }
    d_->worker.stop();
}

void EditorWindow::closeEvent(QCloseEvent* event) {
    if (!requestClose()) {
        event->ignore();
        return;
    }
    QMainWindow::closeEvent(event);
}

bool EditorWindow::eventFilter(QObject* watched, QEvent* event) {
    if (d_ && d_->inlineActive) {
        if (watched == d_->inlineEdit && event->type() == QEvent::KeyPress) {
            auto* ke = static_cast<QKeyEvent*>(event);
            if (ke->key() == Qt::Key_Escape) {
                d_->cancelInlineTextSession();
                return true;
            }
        }
        if (watched == d_->reader->canvas() && event->type() == QEvent::MouseButtonPress) {
            auto* me = static_cast<QMouseEvent*>(event);
            const QPoint pt = me->position().toPoint();
            const bool insideEdit = d_->inlineEdit && d_->inlineEdit->geometry().contains(pt);
            const bool insideBar = d_->inlineBar && d_->inlineBar->geometry().contains(pt);
            if (!insideEdit && !insideBar) {
                if (d_->hasInlineChanges()) {
                    d_->commitInlineTextSession();
                } else {
                    d_->cancelInlineTextSession();
                }
            }
        }
    }
    if (watched == d_->pageJumpEdit && event->type() == QEvent::KeyPress) {
        auto* ke = static_cast<QKeyEvent*>(event);
        if (ke->key() == Qt::Key_Escape) {
            d_->updateTitleAndState();
            d_->reader->canvas()->setFocus(Qt::OtherFocusReason);
            return true;
        }
    }
    return QMainWindow::eventFilter(watched, event);
}
