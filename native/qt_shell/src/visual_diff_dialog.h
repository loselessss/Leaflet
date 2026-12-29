#pragma once

#include "fluent_theme.h"
#include "i18n.h"
#include "pdf_bridge.h"
#include "raster_pool.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QMessageBox>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>

namespace detail {

struct DiffRenderResult {
    QImage overlay;
    double changedPct = 0.0;
    bool hasDiff = false;
};

inline DiffRenderResult computeVisualDiffOverlay(const QImage& rawA, const QImage& rawB) {
    DiffRenderResult out;
    if (rawA.isNull() && rawB.isNull()) return out;
    const QImage a = rawA.isNull() ? QImage(rawB.size(), QImage::Format_ARGB32) : rawA.convertToFormat(QImage::Format_ARGB32);
    const QImage b = rawB.isNull() ? QImage(rawA.size(), QImage::Format_ARGB32) : rawB.convertToFormat(QImage::Format_ARGB32);
    const int w = std::max(a.width(), b.width());
    const int h = std::max(a.height(), b.height());
    if (w <= 0 || h <= 0) return out;

    QImage img(w, h, QImage::Format_ARGB32);
    qint64 changed = 0;
    const qint64 total = static_cast<qint64>(w) * static_cast<qint64>(h);
    for (int y = 0; y < h; ++y) {
        const QRgb* lineA = (y < a.height()) ? reinterpret_cast<const QRgb*>(a.constScanLine(y)) : nullptr;
        const QRgb* lineB = (y < b.height()) ? reinterpret_cast<const QRgb*>(b.constScanLine(y)) : nullptr;
        QRgb* dst = reinterpret_cast<QRgb*>(img.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb pa = (lineA && x < a.width()) ? lineA[x] : qRgba(255, 255, 255, 255);
            const QRgb pb = (lineB && x < b.width()) ? lineB[x] : qRgba(255, 255, 255, 255);
            const int dr = std::abs(qRed(pa) - qRed(pb));
            const int dg = std::abs(qGreen(pa) - qGreen(pb));
            const int db = std::abs(qBlue(pa) - qBlue(pb));
            if (dr + dg + db > 24) {
                ++changed;
                dst[x] = qRgba(220, 38, 38, 255);
            } else {
                const int lum = (qRed(pa) * 299 + qGreen(pa) * 587 + qBlue(pa) * 114) / 1000;
                const int faded = 255 - static_cast<int>((255 - lum) * 0.35);
                dst[x] = qRgba(faded, faded, faded, 255);
            }
        }
    }
    out.overlay = std::move(img);
    out.changedPct = (total > 0) ? (100.0 * static_cast<double>(changed) / static_cast<double>(total)) : 0.0;
    out.hasDiff = (changed > 0);
    return out;
}

} // namespace detail

inline void showVisualDiffDialog(QWidget* parent, const QString& initialPdfPath, bool darkTheme) {
    QDialog dlg(parent);
    dlg.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    dlg.setWindowTitle(trKo("문서 비교 (시각적 차이)"));
    dlg.resize(1120, 760);
    applyWindowDarkTitleBar(&dlg, darkTheme);

    auto* root = new QVBoxLayout(&dlg);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    // File pickers row
    auto* fileRow = new QHBoxLayout();
    fileRow->setSpacing(8);
    auto* labelA = new QLabel(initialPdfPath.isEmpty() ? trKo("(문서 A 없음)") : QFileInfo(initialPdfPath).fileName(), &dlg);
    labelA->setToolTip(initialPdfPath);
    auto* pickABtn = new QPushButton(trKo("문서 A 선택..."), &dlg);
    auto* labelB = new QLabel(trKo("비교할 PDF를 선택하세요"), &dlg);
    labelB->setProperty("role", QStringLiteral("secondary"));
    auto* dupABtn = new QPushButton(trKo("문서 A 복제"), &dlg);
    dupABtn->setObjectName(QStringLiteral("diffDuplicateAButton"));
    dupABtn->setEnabled(!initialPdfPath.isEmpty());
    dupABtn->setToolTip(trKo("현재 문서 A를 B에 복제해 같은 문서의 다른 위치나 페이지를 함께 봅니다"));
    auto* pickBBtn = new QPushButton(trKo("문서 B 선택..."), &dlg);
    pickBBtn->setProperty("accent", true);
    fileRow->addWidget(new QLabel(QStringLiteral("<b>A:</b>"), &dlg));
    fileRow->addWidget(labelA, 1);
    fileRow->addWidget(pickABtn);
    fileRow->addSpacing(12);
    fileRow->addWidget(new QLabel(QStringLiteral("<b>B:</b>"), &dlg));
    fileRow->addWidget(labelB, 1);
    fileRow->addWidget(dupABtn);
    fileRow->addWidget(pickBBtn);
    root->addLayout(fileRow);

    // Controls row
    auto* ctrlRow = new QHBoxLayout();
    ctrlRow->setSpacing(8);
    auto* sideBtn = new QPushButton(trKo("나란히 비교"), &dlg);
    sideBtn->setCheckable(true);
    sideBtn->setChecked(true);
    auto* overlayBtn = new QPushButton(trKo("차이 강조 오버레이"), &dlg);
    overlayBtn->setCheckable(true);
    auto* modeGroup = new QButtonGroup(&dlg);
    modeGroup->setExclusive(true);
    modeGroup->addButton(sideBtn, 0);
    modeGroup->addButton(overlayBtn, 1);

    auto* orientBtn = new QPushButton(trKo("상하 분할"), &dlg);
    orientBtn->setObjectName(QStringLiteral("diffVerticalSplitButton"));
    orientBtn->setCheckable(true);
    orientBtn->setToolTip(trKo("좌우 나란히 보기와 상하 위아래 보기를 전환합니다"));

    auto* syncCheck = new QCheckBox(trKo("동기화"), &dlg);
    syncCheck->setObjectName(QStringLiteral("diffSyncCheck"));
    syncCheck->setChecked(true);
    syncCheck->setToolTip(trKo("A와 B의 페이지 이동 및 스크롤을 함께 맞춥니다"));

    auto* zoomCombo = new QComboBox(&dlg);
    zoomCombo->addItem(QStringLiteral("75%"), 0.75);
    zoomCombo->addItem(QStringLiteral("100%"), 1.0);
    zoomCombo->addItem(QStringLiteral("150%"), 1.5);
    zoomCombo->addItem(QStringLiteral("200%"), 2.0);
    zoomCombo->setCurrentIndex(1);

    auto* prevBtn = new QPushButton(trKo("이전"), &dlg);
    auto* pageLbl = new QLabel(QStringLiteral("0 / 0"), &dlg);
    pageLbl->setMinimumWidth(84);
    pageLbl->setAlignment(Qt::AlignCenter);
    auto* nextBtn = new QPushButton(trKo("다음"), &dlg);
    auto* nextDiffBtn = new QPushButton(trKo("다음 차이 페이지"), &dlg);
    auto* statusBadge = new QLabel(trKo("비교 대기 중"), &dlg);
    statusBadge->setProperty("role", QStringLiteral("secondary"));

    ctrlRow->addWidget(sideBtn);
    ctrlRow->addWidget(overlayBtn);
    ctrlRow->addWidget(orientBtn);
    ctrlRow->addWidget(syncCheck);
    ctrlRow->addSpacing(6);
    ctrlRow->addWidget(zoomCombo);
    ctrlRow->addSpacing(6);
    ctrlRow->addWidget(prevBtn);
    ctrlRow->addWidget(pageLbl);
    ctrlRow->addWidget(nextBtn);
    ctrlRow->addWidget(nextDiffBtn);
    ctrlRow->addStretch(1);
    ctrlRow->addWidget(statusBadge);
    root->addLayout(ctrlRow);

    // View stack: side-by-side (or top/bottom) & overlay
    auto* viewStack = new QStackedWidget(&dlg);
    auto* sideSplit = new QSplitter(Qt::Horizontal, viewStack);

    auto makeScroll = [](QWidget* parentW, QLabel*& outLbl) {
        auto* area = new QScrollArea(parentW);
        area->setAlignment(Qt::AlignCenter);
        outLbl = new QLabel(area);
        outLbl->setAlignment(Qt::AlignCenter);
        area->setWidget(outLbl);
        area->setWidgetResizable(false);
        return area;
    };

    auto makePane = [&](const QString& badgeText, QWidget*& outBar,
                        QToolButton*& outPrev, QLabel*& outPageLbl,
                        QToolButton*& outNext, QScrollArea*& outScroll,
                        QLabel*& outImgLbl) {
        auto* pane = new QWidget(sideSplit);
        auto* vbox = new QVBoxLayout(pane);
        vbox->setContentsMargins(0, 0, 0, 0);
        vbox->setSpacing(0);

        outBar = new QWidget(pane);
        auto* hbox = new QHBoxLayout(outBar);
        hbox->setContentsMargins(8, 3, 8, 3);
        hbox->setSpacing(6);
        auto* badge = new QLabel(QStringLiteral("<b>%1</b>").arg(badgeText), outBar);
        outPrev = new QToolButton(outBar);
        outPrev->setText(QStringLiteral("‹"));
        outPrev->setToolTip(trKo("이전"));
        outPrev->setFixedSize(24, 22);
        outPageLbl = new QLabel(QStringLiteral("0 / 0"), outBar);
        outPageLbl->setMinimumWidth(52);
        outPageLbl->setAlignment(Qt::AlignCenter);
        outNext = new QToolButton(outBar);
        outNext->setText(QStringLiteral("›"));
        outNext->setToolTip(trKo("다음"));
        outNext->setFixedSize(24, 22);
        hbox->addWidget(badge);
        hbox->addStretch(1);
        hbox->addWidget(outPrev);
        hbox->addWidget(outPageLbl);
        hbox->addWidget(outNext);
        hbox->addStretch(1);
        outBar->setVisible(false);

        outScroll = makeScroll(pane, outImgLbl);
        vbox->addWidget(outBar);
        vbox->addWidget(outScroll, 1);
        return pane;
    };

    QWidget* paneABar = nullptr;
    QWidget* paneBBar = nullptr;
    QToolButton* prevABtn = nullptr;
    QToolButton* nextABtn = nullptr;
    QToolButton* prevBBtn = nullptr;
    QToolButton* nextBBtn = nullptr;
    QLabel* pageALbl = nullptr;
    QLabel* pageBLbl = nullptr;
    QLabel* imgALbl = nullptr;
    QLabel* imgBLbl = nullptr;
    QLabel* overlayLbl = nullptr;
    QScrollArea* scrollA = nullptr;
    QScrollArea* scrollB = nullptr;
    QWidget* paneA = makePane(QStringLiteral("A"), paneABar, prevABtn, pageALbl, nextABtn, scrollA, imgALbl);
    QWidget* paneB = makePane(QStringLiteral("B"), paneBBar, prevBBtn, pageBLbl, nextBBtn, scrollB, imgBLbl);
    sideSplit->addWidget(paneA);
    sideSplit->addWidget(paneB);
    sideSplit->setSizes({540, 540});

    QScrollArea* scrollOverlay = makeScroll(viewStack, overlayLbl);
    viewStack->addWidget(sideSplit);
    viewStack->addWidget(scrollOverlay);
    root->addWidget(viewStack, 1);

    // Bidirectional synchronized scrollbars (active when syncCheck is checked)
    bool syncingScroll = false;
    auto bindSync = [&](QScrollBar* src, QScrollBar* dst) {
        QObject::connect(src, &QScrollBar::valueChanged, &dlg, [&, dst](int v) {
            if (syncingScroll || !syncCheck->isChecked()) return;
            syncingScroll = true;
            dst->setValue(v);
            syncingScroll = false;
        });
    };
    bindSync(scrollA->verticalScrollBar(), scrollB->verticalScrollBar());
    bindSync(scrollB->verticalScrollBar(), scrollA->verticalScrollBar());
    bindSync(scrollA->horizontalScrollBar(), scrollB->horizontalScrollBar());
    bindSync(scrollB->horizontalScrollBar(), scrollA->horizontalScrollBar());

    auto defaultPickDir = [](const QString& preferredPath, const QString& fallbackPath) -> QString {
        const QString tempRoot = QDir::cleanPath(QDir::tempPath()).toLower();
        for (const QString& candidate : {preferredPath, fallbackPath}) {
            if (candidate.isEmpty()) continue;
            const QString dirPath = QFileInfo(candidate).absolutePath();
            if (dirPath.isEmpty() || !QDir(dirPath).exists()) continue;
            if (QDir::cleanPath(dirPath).toLower().startsWith(tempRoot)) continue;
            return dirPath;
        }
        const QString docsDir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
        if (!docsDir.isEmpty() && QDir(docsDir).exists()) {
            return docsDir;
        }
        return QDir::homePath();
    };

    struct State {
        QString pathA;
        QString pathB;
        int pagesA = 0;
        int pagesB = 0;
        int pageA = 0;
        int pageB = 0;
        std::shared_ptr<std::atomic<int>> token = std::make_shared<std::atomic<int>>(0);
    };
    auto st = std::make_shared<State>();
    st->pathA = initialPdfPath;
    if (!st->pathA.isEmpty()) st->pagesA = PdfBridge::instance().inspect(st->pathA).pageCount;

    auto renderCurrent = [&, st]() {
        const bool synced = syncCheck->isChecked();
        paneABar->setVisible(!synced);
        paneBBar->setVisible(!synced);

        const int maxPages = std::max(st->pagesA, st->pagesB);
        if (maxPages <= 0) {
            pageLbl->setText(QStringLiteral("0 / 0"));
            pageALbl->setText(QStringLiteral("0 / 0"));
            pageBLbl->setText(QStringLiteral("0 / 0"));
            prevBtn->setEnabled(false);
            nextBtn->setEnabled(false);
            prevABtn->setEnabled(false);
            nextABtn->setEnabled(false);
            prevBBtn->setEnabled(false);
            nextBBtn->setEnabled(false);
            nextDiffBtn->setEnabled(false);
            statusBadge->setText(trKo("비교 대기 중"));
            return;
        }
        if (synced) {
            st->pageA = std::clamp(st->pageA, 0, maxPages - 1);
            st->pageB = st->pageA;
            pageLbl->setText(QStringLiteral("%1 / %2").arg(st->pageA + 1).arg(maxPages));
            prevBtn->setEnabled(st->pageA > 0);
            nextBtn->setEnabled(st->pageA + 1 < maxPages);
        } else {
            st->pageA = (st->pagesA > 0) ? std::clamp(st->pageA, 0, st->pagesA - 1) : 0;
            st->pageB = (st->pagesB > 0) ? std::clamp(st->pageB, 0, st->pagesB - 1) : 0;
            pageLbl->setText(QStringLiteral("A %1 · B %2")
                                 .arg(st->pagesA > 0 ? st->pageA + 1 : 0)
                                 .arg(st->pagesB > 0 ? st->pageB + 1 : 0));
            prevBtn->setEnabled(st->pageA > 0 || st->pageB > 0);
            nextBtn->setEnabled(st->pageA + 1 < st->pagesA || st->pageB + 1 < st->pagesB);
        }
        pageALbl->setText(QStringLiteral("%1 / %2").arg(st->pagesA > 0 ? st->pageA + 1 : 0).arg(st->pagesA));
        pageBLbl->setText(QStringLiteral("%1 / %2").arg(st->pagesB > 0 ? st->pageB + 1 : 0).arg(st->pagesB));
        prevABtn->setEnabled(st->pagesA > 0 && st->pageA > 0);
        nextABtn->setEnabled(st->pageA + 1 < st->pagesA);
        prevBBtn->setEnabled(st->pagesB > 0 && st->pageB > 0);
        nextBBtn->setEnabled(st->pageB + 1 < st->pagesB);
        nextDiffBtn->setEnabled(!st->pathA.isEmpty() && !st->pathB.isEmpty());

        const int gen = st->token->fetch_add(1, std::memory_order_relaxed) + 1;
        const QString pA = st->pathA;
        const QString pB = st->pathB;
        const int pgA = st->pageA;
        const int pgB = st->pageB;
        const bool hasA = (!pA.isEmpty() && pgA < st->pagesA);
        const bool hasB = (!pB.isEmpty() && pgB < st->pagesB);
        const float scale = static_cast<float>(zoomCombo->currentData().toDouble() * 1.25);
        const int maxDim = 2200;
        statusBadge->setText(trKo("렌더링 및 비교 중..."));

        struct PairHolder {
            std::atomic<int> remaining{0};
            QImage a;
            QImage b;
        };
        auto holder = std::make_shared<PairHolder>();
        holder->remaining.store((hasA ? 1 : 0) + (hasB ? 1 : 0), std::memory_order_relaxed);
        auto tok = st->token;
        QPointer<QDialog> safeDlg(&dlg);

        auto finalize = [safeDlg, tok, gen, holder, hasA, hasB, imgALbl, imgBLbl, overlayLbl, statusBadge]() {
            if (!safeDlg || tok->load(std::memory_order_relaxed) != gen) return;
            if (hasA && !holder->a.isNull()) {
                imgALbl->setPixmap(QPixmap::fromImage(holder->a));
                imgALbl->resize(holder->a.size());
            } else {
                imgALbl->clear();
                imgALbl->setText(trKo("페이지 없음"));
                imgALbl->resize(300, 120);
            }
            if (hasB && !holder->b.isNull()) {
                imgBLbl->setPixmap(QPixmap::fromImage(holder->b));
                imgBLbl->resize(holder->b.size());
            } else {
                imgBLbl->clear();
                imgBLbl->setText(trKo("페이지 없음"));
                imgBLbl->resize(300, 120);
            }
            const auto diff = detail::computeVisualDiffOverlay(holder->a, holder->b);
            if (!diff.overlay.isNull()) {
                overlayLbl->setPixmap(QPixmap::fromImage(diff.overlay));
                overlayLbl->resize(diff.overlay.size());
            } else {
                overlayLbl->clear();
            }
            if (!hasA || !hasB) {
                statusBadge->setText(trKo("페이지 수 불일치"));
            } else if (!diff.hasDiff) {
                statusBadge->setText(trKo("동일함"));
            } else {
                statusBadge->setText(
                    trKo("차이 있음 · 변경률 %1%").arg(diff.changedPct, 0, 'f', 2));
            }
        };

        if (holder->remaining.load() == 0) {
            finalize();
            return;
        }
        auto onOne = [safeDlg, tok, gen, holder, finalize](bool isA, QImage img) {
            if (tok->load(std::memory_order_relaxed) != gen) return;
            if (isA) holder->a = std::move(img);
            else holder->b = std::move(img);
            if (holder->remaining.fetch_sub(1, std::memory_order_acq_rel) == 1 && safeDlg) {
                QMetaObject::invokeMethod(safeDlg.data(), finalize, Qt::QueuedConnection);
            }
        };
        if (hasA) {
            RasterWorkerPool::instance().enqueueRenderBgra(
                1, trKo("비교 A · p.%1").arg(pgA + 1), pA, pgA, scale, maxDim, false,
                [tok, gen]() { return tok->load(std::memory_order_relaxed) != gen; },
                [onOne](QImage img) { onOne(true, std::move(img)); });
        }
        if (hasB) {
            RasterWorkerPool::instance().enqueueRenderBgra(
                1, trKo("비교 B · p.%1").arg(pgB + 1), pB, pgB, scale, maxDim, false,
                [tok, gen]() { return tok->load(std::memory_order_relaxed) != gen; },
                [onOne](QImage img) { onOne(false, std::move(img)); });
        }
    };

    QObject::connect(pickABtn, &QPushButton::clicked, &dlg, [&, st]() {
        const QString f = QFileDialog::getOpenFileName(
            &dlg, trKo("문서 A 선택"), defaultPickDir(st->pathA, st->pathB), trKo("PDF 파일 (*.pdf)"));
        if (f.isEmpty()) return;
        st->pathA = f;
        st->pagesA = PdfBridge::instance().inspect(f).pageCount;
        st->pageA = 0;
        labelA->setText(QFileInfo(f).fileName());
        labelA->setToolTip(f);
        dupABtn->setEnabled(true);
        renderCurrent();
    });
    QObject::connect(dupABtn, &QPushButton::clicked, &dlg, [&, st]() {
        if (st->pathA.isEmpty()) return;
        st->pathB = st->pathA;
        st->pagesB = st->pagesA;
        st->pageB = st->pageA;
        labelB->setText(QFileInfo(st->pathB).fileName());
        labelB->setToolTip(st->pathB);
        sideBtn->setChecked(true);
        syncCheck->setChecked(false);
        renderCurrent();
    });
    QObject::connect(pickBBtn, &QPushButton::clicked, &dlg, [&, st]() {
        const QString f = QFileDialog::getOpenFileName(
            &dlg, trKo("문서 B 선택"), defaultPickDir(st->pathB, st->pathA), trKo("PDF 파일 (*.pdf)"));
        if (f.isEmpty()) return;
        st->pathB = f;
        st->pagesB = PdfBridge::instance().inspect(f).pageCount;
        st->pageB = syncCheck->isChecked() ? st->pageA : 0;
        labelB->setText(QFileInfo(f).fileName());
        labelB->setToolTip(f);
        renderCurrent();
    });
    QObject::connect(modeGroup, &QButtonGroup::idToggled, &dlg, [viewStack, orientBtn](int id, bool checked) {
        if (checked) {
            viewStack->setCurrentIndex(id);
            orientBtn->setEnabled(id == 0);
        }
    });
    QObject::connect(orientBtn, &QPushButton::toggled, &dlg, [sideSplit](bool vertical) {
        sideSplit->setOrientation(vertical ? Qt::Vertical : Qt::Horizontal);
        const int span = vertical ? std::max(200, sideSplit->height()) : std::max(200, sideSplit->width());
        sideSplit->setSizes({span / 2, span / 2});
    });
    QObject::connect(syncCheck, &QCheckBox::toggled, &dlg, [&, st](bool checked) {
        if (checked) {
            st->pageB = st->pageA;
            syncingScroll = true;
            scrollB->verticalScrollBar()->setValue(scrollA->verticalScrollBar()->value());
            scrollB->horizontalScrollBar()->setValue(scrollA->horizontalScrollBar()->value());
            syncingScroll = false;
        }
        renderCurrent();
    });
    QObject::connect(zoomCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dlg, [renderCurrent](int) {
        renderCurrent();
    });
    QObject::connect(prevBtn, &QPushButton::clicked, &dlg, [st, syncCheck, renderCurrent]() {
        if (syncCheck->isChecked()) {
            if (st->pageA > 0) {
                --st->pageA;
                st->pageB = st->pageA;
                renderCurrent();
            }
        } else if (st->pageA > 0 || st->pageB > 0) {
            if (st->pageA > 0) --st->pageA;
            if (st->pageB > 0) --st->pageB;
            renderCurrent();
        }
    });
    QObject::connect(nextBtn, &QPushButton::clicked, &dlg, [st, syncCheck, renderCurrent]() {
        if (syncCheck->isChecked()) {
            const int maxPages = std::max(st->pagesA, st->pagesB);
            if (st->pageA + 1 < maxPages) {
                ++st->pageA;
                st->pageB = st->pageA;
                renderCurrent();
            }
        } else if (st->pageA + 1 < st->pagesA || st->pageB + 1 < st->pagesB) {
            if (st->pageA + 1 < st->pagesA) ++st->pageA;
            if (st->pageB + 1 < st->pagesB) ++st->pageB;
            renderCurrent();
        }
    });
    QObject::connect(prevABtn, &QToolButton::clicked, &dlg, [st, renderCurrent]() {
        if (st->pageA > 0) {
            --st->pageA;
            renderCurrent();
        }
    });
    QObject::connect(nextABtn, &QToolButton::clicked, &dlg, [st, renderCurrent]() {
        if (st->pageA + 1 < st->pagesA) {
            ++st->pageA;
            renderCurrent();
        }
    });
    QObject::connect(prevBBtn, &QToolButton::clicked, &dlg, [st, renderCurrent]() {
        if (st->pageB > 0) {
            --st->pageB;
            renderCurrent();
        }
    });
    QObject::connect(nextBBtn, &QToolButton::clicked, &dlg, [st, renderCurrent]() {
        if (st->pageB + 1 < st->pagesB) {
            ++st->pageB;
            renderCurrent();
        }
    });
    QObject::connect(nextDiffBtn, &QPushButton::clicked, &dlg, [&, st]() {
        if (st->pathA.isEmpty() || st->pathB.isEmpty()) return;
        const int maxPages = std::max(st->pagesA, st->pagesB);
        for (int off = 1; off <= maxPages; ++off) {
            const int pg = (st->pageA + off) % maxPages;
            if (pg >= st->pagesA || pg >= st->pagesB) {
                st->pageA = pg;
                st->pageB = pg;
                renderCurrent();
                return;
            }
            const QImage ia = PdfBridge::instance().renderBgra(st->pathA, pg, 0.35f, 480);
            const QImage ib = PdfBridge::instance().renderBgra(st->pathB, pg, 0.35f, 480);
            if (detail::computeVisualDiffOverlay(ia, ib).hasDiff) {
                st->pageA = pg;
                st->pageB = pg;
                renderCurrent();
                return;
            }
        }
        statusBadge->setText(trKo("모든 페이지가 동일합니다."));
    });

    renderCurrent();
    dlg.exec();
    st->token->fetch_add(1, std::memory_order_relaxed);
}
