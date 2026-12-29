#include "signature_dialog.h"
#include "i18n.h"

#include "fluent_icons.h"
#include "fluent_theme.h"
#include "window_chrome.h"

#include <QCheckBox>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QStandardPaths>
#include <QStyle>
#include <QTabWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace {

constexpr int kMaxSavedSignatures = 12;

QString signatureLibraryDir() {
    const QString local = qEnvironmentVariable("LOCALAPPDATA");
    const QString base = local.isEmpty()
                             ? QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
                             : (local + QStringLiteral("/sPDF"));
    const QString dir = base + QStringLiteral("/signatures");
    QDir().mkpath(dir);
    return dir;
}

QImage trimTransparentMargins(const QImage& src, int padPx) {
    if (src.isNull()) return {};
    const QImage rgba = (src.format() == QImage::Format_RGBA8888)
                            ? src
                            : src.convertToFormat(QImage::Format_RGBA8888);
    const int w = rgba.width();
    const int h = rgba.height();
    int minX = w, minY = h, maxX = -1, maxY = -1;
    for (int y = 0; y < h; ++y) {
        const uchar* row = rgba.constScanLine(y);
        for (int x = 0; x < w; ++x) {
            if (row[x * 4 + 3] > 8) {
                if (x < minX) minX = x;
                if (x > maxX) maxX = x;
                if (y < minY) minY = y;
                if (y > maxY) maxY = y;
            }
        }
    }
    if (maxX < minX || maxY < minY) return {};
    const int x0 = std::max(0, minX - padPx);
    const int y0 = std::max(0, minY - padPx);
    const int x1 = std::min(w - 1, maxX + padPx);
    const int y1 = std::min(h - 1, maxY + padPx);
    return rgba.copy(QRect(x0, y0, x1 - x0 + 1, y1 - y0 + 1));
}

bool hasMeaningfulTransparency(const QImage& img) {
    if (img.isNull() || !img.hasAlphaChannel()) return false;
    const QImage rgba = img.convertToFormat(QImage::Format_RGBA8888);
    const int stepX = std::max(1, rgba.width() / 64);
    const int stepY = std::max(1, rgba.height() / 64);
    for (int y = 0; y < rgba.height(); y += stepY) {
        const uchar* row = rgba.constScanLine(y);
        for (int x = 0; x < rgba.width(); x += stepX) {
            if (row[x * 4 + 3] < 240) return true;
        }
    }
    return false;
}

class SignaturePadWidget : public QWidget {
public:
    explicit SignaturePadWidget(QWidget* parent = nullptr) : QWidget(parent) {
        setMinimumSize(440, 180);
        setCursor(Qt::CrossCursor);
        setMouseTracking(false);
    }

    void setInkColor(const QColor& c) { inkColor_ = c; }
    void setPenWidth(double w) { penWidth_ = std::clamp(w, 1.0, 10.0); }
    std::function<void()> onStrokeStarted;

    bool isEmpty() const { return strokes_.isEmpty(); }
    void clear() {
        strokes_.clear();
        active_ = false;
        update();
    }
    void undo() {
        if (!strokes_.isEmpty()) {
            strokes_.removeLast();
            update();
        }
    }

    QImage exportTransparentImage() const {
        if (strokes_.isEmpty()) return {};
        constexpr qreal kScale = 2.0;
        QImage img(size() * kScale, QImage::Format_RGBA8888);
        img.fill(Qt::transparent);
        QPainter p(&img);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.scale(kScale, kScale);
        for (const auto& s : strokes_) {
            QPen pen(s.color, s.width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            p.setPen(pen);
            p.setBrush(Qt::NoBrush);
            if (s.points.size() == 1) {
                p.setBrush(s.color);
                p.setPen(Qt::NoPen);
                p.drawEllipse(s.points[0], s.width * 0.5, s.width * 0.5);
            } else {
                QPainterPath path(s.points[0]);
                for (int i = 1; i < s.points.size(); ++i) {
                    const QPointF mid = (s.points[i - 1] + s.points[i]) * 0.5;
                    path.quadTo(s.points[i - 1], mid);
                }
                path.lineTo(s.points.last());
                p.drawPath(path);
            }
        }
        p.end();
        return trimTransparentMargins(img, 12);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.fillRect(rect(), QColor(255, 255, 255));

        p.setPen(QPen(QColor(212, 218, 228), 1.0));
        p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 6.0, 6.0);

        // Signature guide baseline
        const qreal baseY = height() * 0.74;
        QPen guidePen(QColor(203, 213, 225), 1.0, Qt::DashLine);
        p.setPen(guidePen);
        p.drawLine(QPointF(24.0, baseY), QPointF(width() - 24.0, baseY));

        if (strokes_.isEmpty()) {
            p.setPen(QColor(148, 163, 184));
            p.drawText(rect(), Qt::AlignCenter, trKo("여기에 마우스나 펜으로 서명을 그리세요"));
            return;
        }

        for (const auto& s : strokes_) {
            if (s.points.size() == 1) {
                p.setBrush(s.color);
                p.setPen(Qt::NoPen);
                p.drawEllipse(s.points[0], s.width * 0.5, s.width * 0.5);
            } else {
                QPen pen(s.color, s.width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
                p.setPen(pen);
                p.setBrush(Qt::NoBrush);
                QPainterPath path(s.points[0]);
                for (int i = 1; i < s.points.size(); ++i) {
                    const QPointF mid = (s.points[i - 1] + s.points[i]) * 0.5;
                    path.quadTo(s.points[i - 1], mid);
                }
                path.lineTo(s.points.last());
                p.drawPath(path);
            }
        }
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() != Qt::LeftButton) return;
        if (onStrokeStarted) onStrokeStarted();
        Stroke s;
        s.color = inkColor_;
        s.width = penWidth_;
        s.points.append(event->position());
        strokes_.append(std::move(s));
        active_ = true;
        update();
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (!active_ || strokes_.isEmpty()) return;
        const QPointF pt = event->position();
        if ((pt - strokes_.last().points.last()).manhattanLength() >= 1.2) {
            strokes_.last().points.append(pt);
            update();
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton) {
            active_ = false;
        }
    }

private:
    struct Stroke {
        QColor color;
        double width = 2.8;
        QVector<QPointF> points;
    };

    QColor inkColor_{17, 24, 39};
    double penWidth_ = 2.8;
    bool active_ = false;
    QVector<Stroke> strokes_;
};

class CheckerPreviewWidget : public QWidget {
public:
    explicit CheckerPreviewWidget(QWidget* parent = nullptr) : QWidget(parent) {
        setMinimumSize(440, 180);
    }

    void setPreviewImage(const QImage& img, double opacity = 1.0) {
        img_ = img;
        opacity_ = std::clamp(opacity, 0.05, 1.0);
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);

        const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        QPainterPath clip;
        clip.addRoundedRect(r, 6.0, 6.0);
        p.save();
        p.setClipPath(clip);

        constexpr int kCell = 12;
        for (int y = 0; y < height(); y += kCell) {
            for (int x = 0; x < width(); x += kCell) {
                const bool light = (((x / kCell) + (y / kCell)) % 2) == 0;
                p.fillRect(x, y, kCell, kCell, light ? QColor(245, 247, 250) : QColor(225, 230, 238));
            }
        }

        if (img_.isNull()) {
            p.setPen(QColor(100, 116, 139));
            p.drawText(rect(), Qt::AlignCenter, trKo("도장 또는 서명 이미지 파일을 선택하세요 (PNG, JPG, BMP, WebP)"));
        } else {
            const QRectF inner = r.adjusted(14.0, 14.0, -14.0, -14.0);
            const QSizeF scaled = QSizeF(img_.size()).scaled(inner.size(), Qt::KeepAspectRatio);
            const QRectF dst(
                inner.center().x() - scaled.width() * 0.5,
                inner.center().y() - scaled.height() * 0.5,
                scaled.width(), scaled.height());
            p.setOpacity(opacity_);
            p.drawImage(dst, img_);
        }
        p.restore();

        p.setPen(QPen(QColor(203, 213, 225), 1.0));
        p.drawRoundedRect(r, 6.0, 6.0);
    }

private:
    QImage img_;
    double opacity_ = 1.0;
};

} // namespace

QImage removeStampWhiteBackground(const QImage& src, int threshold, bool trimTransparent) {
    if (src.isNull()) return {};
    QImage img = src.convertToFormat(QImage::Format_RGBA8888);
    const int thresh = std::clamp(threshold, 150, 252);
    const int feather = 28;
    for (int y = 0; y < img.height(); ++y) {
        uchar* row = img.scanLine(y);
        for (int x = 0; x < img.width(); ++x) {
            uchar* px = row + x * 4;
            const int r = px[0];
            const int g = px[1];
            const int b = px[2];
            const int a = px[3];
            if (a == 0) continue;
            const double lum = 0.299 * r + 0.587 * g + 0.114 * b;
            const int sat = std::max({r, g, b}) - std::min({r, g, b});
            if (lum >= thresh && sat <= 32) {
                px[3] = 0;
            } else if (lum >= thresh - feather && sat <= 42) {
                const double t = std::clamp((static_cast<double>(thresh) - lum) / static_cast<double>(feather), 0.0, 1.0);
                px[3] = static_cast<uchar>(std::lround(a * t));
            }
        }
    }
    if (trimTransparent) {
        QImage trimmed = trimTransparentMargins(img, 8);
        if (!trimmed.isNull()) return trimmed;
    }
    return img;
}

bool showSignatureDialog(QWidget* parent, bool darkTheme, SignatureResult* out) {
    if (!out) return false;

    QDialog dlg(parent);
    dlg.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    dlg.setWindowTitle(trKo("서명 / 도장 삽입"));
    dlg.setMinimumWidth(520);
    applyWindowDarkTitleBar(&dlg, darkTheme);

    auto* root = new QVBoxLayout(&dlg);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    auto* tabs = new QTabWidget(&dlg);

    // --- Tab 1: Pen Signature ---
    auto* drawTab = new QWidget(tabs);
    auto* drawLayout = new QVBoxLayout(drawTab);
    drawLayout->setContentsMargins(8, 10, 8, 8);
    drawLayout->setSpacing(8);

    auto* pad = new SignaturePadWidget(drawTab);
    drawLayout->addWidget(pad, 1);

    auto* drawCtrl = new QHBoxLayout();
    drawCtrl->setSpacing(8);
    auto* colorLbl = new QLabel(trKo("색상:"), drawTab);
    drawCtrl->addWidget(colorLbl);

    auto makeSwatch = [&](const QColor& c, const QString& tip) {
        auto* btn = new QToolButton(drawTab);
        btn->setFixedSize(24, 24);
        btn->setToolTip(tip);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setStyleSheet(QStringLiteral(
            "QToolButton { background: %1; border: 2px solid #94A3B8; border-radius: 12px; }"
            "QToolButton:hover { border-color: #2563EB; }").arg(c.name()));
        QObject::connect(btn, &QToolButton::clicked, &dlg, [pad, c]() { pad->setInkColor(c); });
        drawCtrl->addWidget(btn);
    };
    makeSwatch(QColor(17, 24, 39), trKo("검정 잉크"));
    makeSwatch(QColor(29, 78, 216), trKo("파랑 잉크"));
    makeSwatch(QColor(200, 30, 30), trKo("도장 빨강"));

    drawCtrl->addSpacing(8);
    drawCtrl->addWidget(new QLabel(trKo("굵기:"), drawTab));
    auto* widthSlider = new QSlider(Qt::Horizontal, drawTab);
    widthSlider->setRange(15, 60);
    widthSlider->setValue(28);
    widthSlider->setFixedWidth(96);
    QObject::connect(widthSlider, &QSlider::valueChanged, &dlg, [pad](int v) {
        pad->setPenWidth(static_cast<double>(v) / 10.0);
    });
    drawCtrl->addWidget(widthSlider);
    drawCtrl->addStretch(1);

    auto* undoBtn = new QPushButton(trKo("되돌리기"), drawTab);
    auto* clearBtn = new QPushButton(trKo("지우기"), drawTab);
    QObject::connect(undoBtn, &QPushButton::clicked, pad, &SignaturePadWidget::undo);
    QObject::connect(clearBtn, &QPushButton::clicked, pad, &SignaturePadWidget::clear);
    drawCtrl->addWidget(undoBtn);
    drawCtrl->addWidget(clearBtn);
    drawLayout->addLayout(drawCtrl);

    tabs->addTab(drawTab, trKo("직접 그리기"));

    // --- Tab 2: Stamp / Signature Image ---
    auto* imgTab = new QWidget(tabs);
    auto* imgLayout = new QVBoxLayout(imgTab);
    imgLayout->setContentsMargins(8, 10, 8, 8);
    imgLayout->setSpacing(8);

    auto* preview = new CheckerPreviewWidget(imgTab);
    imgLayout->addWidget(preview, 1);

    QImage rawImage;
    QImage processedImage;

    auto* imgBtnRow = new QHBoxLayout();
    auto* pickImgBtn = new QPushButton(trKo("이미지 파일 선택..."), imgTab);
    auto* imgNameLbl = new QLabel(trKo("선택된 파일 없음"), imgTab);
    imgNameLbl->setProperty("role", QStringLiteral("secondary"));
    imgBtnRow->addWidget(pickImgBtn);
    imgBtnRow->addWidget(imgNameLbl, 1);
    imgLayout->addLayout(imgBtnRow);

    auto* bgRow = new QHBoxLayout();
    bgRow->setSpacing(8);
    auto* removeBgChk = new QCheckBox(trKo("배경 자동 투명화"), imgTab);
    removeBgChk->setChecked(true);
    auto* threshLbl = new QLabel(trKo("민감도:"), imgTab);
    auto* threshSlider = new QSlider(Qt::Horizontal, imgTab);
    threshSlider->setRange(170, 250);
    threshSlider->setValue(232);
    threshSlider->setFixedWidth(120);
    auto* trimChk = new QCheckBox(trKo("여백 자동 자르기"), imgTab);
    trimChk->setChecked(true);
    bgRow->addWidget(removeBgChk);
    bgRow->addWidget(threshLbl);
    bgRow->addWidget(threshSlider);
    bgRow->addStretch(1);
    bgRow->addWidget(trimChk);
    imgLayout->addLayout(bgRow);

    auto* opacitySlider = new QSlider(Qt::Horizontal, &dlg);
    opacitySlider->setRange(20, 100);
    opacitySlider->setValue(100);

    auto rebuildProcessedImage = [&]() {
        if (rawImage.isNull()) {
            processedImage = {};
            preview->setPreviewImage({}, 1.0);
            return;
        }
        if (removeBgChk->isChecked()) {
            processedImage = removeStampWhiteBackground(rawImage, threshSlider->value(), trimChk->isChecked());
        } else {
            QImage rgba = rawImage.convertToFormat(QImage::Format_RGBA8888);
            processedImage = trimChk->isChecked() ? trimTransparentMargins(rgba, 8) : rgba;
            if (processedImage.isNull()) processedImage = rgba;
        }
        preview->setPreviewImage(processedImage, static_cast<double>(opacitySlider->value()) / 100.0);
    };

    QImage selectedSavedImage;
    QString selectedSavedPath;
    std::function<void()> rebuildLibrary;
    auto* saveLibChk = new QCheckBox(trKo("보관함에 저장"), &dlg);
    saveLibChk->setChecked(true);
    auto clearLibrarySelection = [&]() {
        if (selectedSavedPath.isEmpty() && selectedSavedImage.isNull()) return;
        selectedSavedPath.clear();
        selectedSavedImage = {};
        saveLibChk->setChecked(true);
        if (rebuildLibrary) rebuildLibrary();
    };
    pad->onStrokeStarted = clearLibrarySelection;

    QObject::connect(pickImgBtn, &QPushButton::clicked, &dlg, [&]() {
        const QString path = QFileDialog::getOpenFileName(
            &dlg, trKo("서명 또는 도장 이미지 선택"), QString(),
            trKo("이미지 파일 (*.png *.jpg *.jpeg *.bmp *.webp);;모든 파일 (*.*)"));
        if (path.isEmpty()) return;
        QImage loaded(path);
        if (loaded.isNull()) {
            QMessageBox::warning(&dlg, QStringLiteral("Leaflet"), trKo("이미지를 열 수 없습니다."));
            return;
        }
        clearLibrarySelection();
        rawImage = loaded;
        imgNameLbl->setText(QFileInfo(path).fileName());
        removeBgChk->setChecked(!hasMeaningfulTransparency(loaded));
        rebuildProcessedImage();
    });
    QObject::connect(removeBgChk, &QCheckBox::toggled, &dlg, [&](bool on) {
        threshSlider->setEnabled(on);
        rebuildProcessedImage();
    });
    QObject::connect(threshSlider, &QSlider::valueChanged, &dlg, [&]() { rebuildProcessedImage(); });
    QObject::connect(trimChk, &QCheckBox::toggled, &dlg, [&]() { rebuildProcessedImage(); });
    QObject::connect(opacitySlider, &QSlider::valueChanged, &dlg, [&]() {
        if (!processedImage.isNull()) {
            preview->setPreviewImage(processedImage, static_cast<double>(opacitySlider->value()) / 100.0);
        }
    });

    tabs->addTab(imgTab, trKo("이미지 불러오기 (도장·서명)"));
    root->addWidget(tabs, 1);

    // --- Saved Library Strip ---
    auto* libLabel = new QLabel(trKo("저장된 서명 / 도장 보관함"), &dlg);
    libLabel->setProperty("role", QStringLiteral("secondary"));
    root->addWidget(libLabel);

    auto* libScroll = new QScrollArea(&dlg);
    libScroll->setWidgetResizable(true);
    libScroll->setFixedHeight(74);
    libScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    libScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* libHost = new QWidget(libScroll);
    auto* libLayout = new QHBoxLayout(libHost);
    libLayout->setContentsMargins(4, 4, 4, 4);
    libLayout->setSpacing(8);
    libScroll->setWidget(libHost);
    root->addWidget(libScroll);

    rebuildLibrary = [&]() {
        while (QLayoutItem* item = libLayout->takeAt(0)) {
            if (auto* w = item->widget()) w->deleteLater();
            delete item;
        }
        const QDir dir(signatureLibraryDir());
        const QFileInfoList files = dir.entryInfoList(
            {QStringLiteral("*.png")}, QDir::Files, QDir::Time);
        if (files.isEmpty()) {
            auto* emptyLbl = new QLabel(trKo("저장된 항목이 없습니다. 새 서명/도장을 배치하면 여기에 보관됩니다."), libHost);
            emptyLbl->setProperty("role", QStringLiteral("secondary"));
            libLayout->addWidget(emptyLbl);
            libLayout->addStretch(1);
            return;
        }
        for (const QFileInfo& fi : files) {
            const QString fp = fi.absoluteFilePath();
            QImage thumb(fp);
            if (thumb.isNull()) continue;

            auto* card = new QFrame(libHost);
            const bool isSel = (fp == selectedSavedPath);
            card->setFixedSize(96, 56);
            card->setStyleSheet(QStringLiteral(
                "QFrame { background: #FFFFFF; border: %1px solid %2; border-radius: 6px; }")
                .arg(isSel ? QStringLiteral("2") : QStringLiteral("1"))
                .arg(isSel ? QStringLiteral("#2563EB") : QStringLiteral("#CBD5E1")));

            auto* selectBtn = new QToolButton(card);
            selectBtn->setGeometry(2, 2, 92, 52);
            selectBtn->setIcon(QIcon(QPixmap::fromImage(thumb.scaled(80, 40, Qt::KeepAspectRatio, Qt::SmoothTransformation))));
            selectBtn->setIconSize(QSize(80, 40));
            selectBtn->setStyleSheet(QStringLiteral("QToolButton { border: none; background: transparent; }"));
            selectBtn->setCursor(Qt::PointingHandCursor);
            selectBtn->setToolTip(trKo("클릭하여 선택"));
            QObject::connect(selectBtn, &QToolButton::clicked, &dlg, [&, fp, thumb]() {
                selectedSavedPath = fp;
                selectedSavedImage = thumb.convertToFormat(QImage::Format_RGBA8888);
                saveLibChk->setChecked(false);
                rebuildLibrary();
            });

            auto* delBtn = new QToolButton(card);
            delBtn->setGeometry(76, 2, 18, 18);
            delBtn->setIcon(fluentIcon(QStringLiteral("close"), QColor(100, 116, 139), 10));
            delBtn->setIconSize(QSize(10, 10));
            delBtn->setToolTip(trKo("보관함에서 삭제"));
            delBtn->setCursor(Qt::PointingHandCursor);
            delBtn->setStyleSheet(QStringLiteral("QToolButton { border: none; background: rgba(255,255,255,210); border-radius: 9px; }"));
            QObject::connect(delBtn, &QToolButton::clicked, &dlg, [&, fp]() {
                QFile::remove(fp);
                if (selectedSavedPath == fp) {
                    selectedSavedPath.clear();
                    selectedSavedImage = {};
                }
                rebuildLibrary();
            });
            delBtn->raise();
            libLayout->addWidget(card);
        }
        libLayout->addStretch(1);
    };
    rebuildLibrary();

    QObject::connect(tabs, &QTabWidget::currentChanged, &dlg, [&]() {
        if (!selectedSavedPath.isEmpty()) {
            selectedSavedPath.clear();
            selectedSavedImage = {};
            saveLibChk->setChecked(true);
            rebuildLibrary();
        }
    });

    // --- Opacity + Save checkbox ---
    auto* optRow = new QHBoxLayout();
    optRow->addWidget(new QLabel(trKo("투명도:"), &dlg));
    auto* opacityValLbl = new QLabel(QStringLiteral("100%"), &dlg);
    opacityValLbl->setFixedWidth(40);
    opacitySlider->setFixedWidth(130);
    QObject::connect(opacitySlider, &QSlider::valueChanged, &dlg, [opacityValLbl](int v) {
        opacityValLbl->setText(QStringLiteral("%1%").arg(v));
    });
    optRow->addWidget(opacitySlider);
    optRow->addWidget(opacityValLbl);
    optRow->addStretch(1);
    optRow->addWidget(saveLibChk);
    root->addLayout(optRow);

    // --- Buttons ---
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    if (auto* okBtn = bb->button(QDialogButtonBox::Ok)) {
        okBtn->setText(trKo("배치 위치 선택"));
        okBtn->setProperty("accent", true);
        okBtn->style()->unpolish(okBtn);
        okBtn->style()->polish(okBtn);
    }
    if (auto* cancelBtn = bb->button(QDialogButtonBox::Cancel)) {
        cancelBtn->setText(trKo("취소"));
    }
    QObject::connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    QObject::connect(bb, &QDialogButtonBox::accepted, &dlg, [&]() {
        QImage chosen;
        bool fromLibrary = false;
        if (!selectedSavedImage.isNull()) {
            chosen = selectedSavedImage;
            fromLibrary = true;
        } else if (tabs->currentIndex() == 0) {
            chosen = pad->exportTransparentImage();
        } else {
            chosen = processedImage;
        }
        if (chosen.isNull()) {
            QMessageBox::information(
                &dlg, QStringLiteral("Leaflet"),
                trKo("서명을 그리거나 이미지·보관함 항목을 먼저 선택하세요."));
            return;
        }
        if (!fromLibrary && saveLibChk->isChecked()) {
            const QDir dir(signatureLibraryDir());
            const QString fname = QStringLiteral("sig_%1.png")
                                      .arg(QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd_HHmmss_zzz")));
            chosen.save(dir.filePath(fname), "PNG");
            const QFileInfoList all = dir.entryInfoList({QStringLiteral("*.png")}, QDir::Files, QDir::Time);
            for (int i = kMaxSavedSignatures; i < all.size(); ++i) {
                QFile::remove(all[i].absoluteFilePath());
            }
        }
        out->image = chosen.convertToFormat(QImage::Format_RGBA8888);
        out->opacity = static_cast<double>(opacitySlider->value()) / 100.0;
        dlg.accept();
    });
    root->addWidget(bb);

    return dlg.exec() == QDialog::Accepted;
}
