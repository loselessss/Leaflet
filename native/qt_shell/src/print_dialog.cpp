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

#include <QAbstractSpinBox>
#include <QAction>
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
void MainWindow::printCurrentDocument() {
    ReaderTab* tab = currentTab();
    if (!tab || !tab->canvas()->hasDocument()) {
        statusBar()->showMessage(trKo("인쇄할 문서가 열려 있지 않습니다."), 3000);
        return;
    }
    const QString pdfPath = tab->canvas()->pdfPath();
    const int pageCount = tab->canvas()->pageCount();
    const int curPage = tab->canvas()->currentPage();
    if (pdfPath.isEmpty() || pageCount <= 0) {
        QMessageBox::warning(this, trKo("인쇄 오류"), trKo("인쇄할 PDF 데이터를 찾을 수 없습니다."));
        return;
    }
    if (!PdfBridge::instance().canPrint(pdfPath)) {
        QMessageBox::warning(this, trKo("인쇄 제한"), trKo("이 문서는 인쇄가 제한되어 있습니다."));
        return;
    }

    const QString docName = QFileInfo(tab->displayPath()).completeBaseName();

    auto initPrinter = [&](QPrinter* pr, const QString& duplexMode) {
        pr->setDocName(docName);
        if (duplexMode == QStringLiteral("long")) {
            pr->setDuplex(QPrinter::DuplexLongSide);
        } else if (duplexMode == QStringLiteral("short")) {
            pr->setDuplex(QPrinter::DuplexShortSide);
        } else {
            pr->setDuplex(QPrinter::DuplexNone);
        }
    };

    QDialog dlg(this);
    dlg.setWindowTitle(trKo("인쇄"));
    dlg.resize(1050, 720);

    auto* layout = new QHBoxLayout(&dlg);
    auto* controls = new QFrame(&dlg);
    controls->setObjectName(QStringLiteral("printSettingsCard"));
    controls->setMinimumWidth(320);
    controls->setMaximumWidth(395);
    auto* side = new QVBoxLayout(controls);
    side->setContentsMargins(18, 18, 18, 18);
    side->setSpacing(12);

    auto* settingsHeader = new QHBoxLayout();
    auto* settingsIcon = new QLabel(controls);
    settingsIcon->setPixmap(fluentIcon(QStringLiteral("print"), QColor(), 20).pixmap(20, 20));
    auto* settingsTitle = new QLabel(trKo("인쇄 설정"), controls);
    settingsTitle->setProperty("role", QStringLiteral("cardTitle"));
    settingsHeader->addWidget(settingsIcon);
    settingsHeader->addWidget(settingsTitle);
    settingsHeader->addStretch(1);
    side->addLayout(settingsHeader);

    auto* desc = new QLabel(trKo("미리보기를 확인하면서 출력 옵션을 선택하세요."), controls);
    desc->setProperty("role", QStringLiteral("secondary"));
    desc->setWordWrap(true);
    side->addWidget(desc);

    auto* form = new QFormLayout();
    form->setVerticalSpacing(10);

    QPrinter previewPrinter(QPrinter::HighResolution);
    initPrinter(&previewPrinter, settings_.printDuplexMode());

    auto* printerCombo = new QComboBox(controls);
    const QList<QPrinterInfo> printers = QPrinterInfo::availablePrinters();
    for (const QPrinterInfo& info : printers) {
        printerCombo->addItem(info.printerName(), info.printerName());
    }
    const QString defaultPrinterName = previewPrinter.printerName();
    const int defIdx = printerCombo->findData(defaultPrinterName);
    if (defIdx >= 0) {
        printerCombo->setCurrentIndex(defIdx);
    } else if (!defaultPrinterName.isEmpty()) {
        printerCombo->insertItem(0, defaultPrinterName, defaultPrinterName);
        printerCombo->setCurrentIndex(0);
    }
    if (printerCombo->count() == 0) {
        printerCombo->addItem(trKo("기본 프린터"), QString());
        printerCombo->setEnabled(false);
    }
    form->addRow(trKo("프린터:"), printerCombo);

    auto* modeCombo = new QComboBox(controls);
    modeCombo->addItem(trKo("전체 페이지"), QStringLiteral("all"));
    modeCombo->addItem(trKo("현재 페이지"), QStringLiteral("current"));
    modeCombo->addItem(trKo("지정한 페이지"), QStringLiteral("range"));
    form->addRow(trKo("인쇄 범위:"), modeCombo);

    auto makeStepper = [](QSpinBox* spin, QWidget* host, int spinWidth,
                          const QString& decTip, const QString& incTip) {
        spin->setButtonSymbols(QAbstractSpinBox::NoButtons);
        spin->setAlignment(Qt::AlignCenter);
        spin->setFixedWidth(spinWidth);
        auto* box = new QWidget(host);
        box->setProperty("stepperBox", true);
        auto* row = new QHBoxLayout(box);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(2);
        auto* minusBtn = new QToolButton(box);
        minusBtn->setIcon(fluentIcon(QStringLiteral("minus"), QColor(), 12));
        minusBtn->setIconSize(QSize(12, 12));
        minusBtn->setAutoRepeat(true);
        minusBtn->setFixedSize(28, 28);
        minusBtn->setCursor(Qt::PointingHandCursor);
        minusBtn->setToolTip(decTip);
        auto* plusBtn = new QToolButton(box);
        plusBtn->setIcon(fluentIcon(QStringLiteral("plus"), QColor(), 12));
        plusBtn->setIconSize(QSize(12, 12));
        plusBtn->setAutoRepeat(true);
        plusBtn->setFixedSize(28, 28);
        plusBtn->setCursor(Qt::PointingHandCursor);
        plusBtn->setToolTip(incTip);
        QObject::connect(minusBtn, &QToolButton::clicked, spin, &QSpinBox::stepDown);
        QObject::connect(plusBtn, &QToolButton::clicked, spin, &QSpinBox::stepUp);
        row->addWidget(minusBtn);
        row->addWidget(spin);
        row->addWidget(plusBtn);
        return box;
    };

    auto* rangeBox = new QWidget(controls);
    auto* rangeLayout = new QHBoxLayout(rangeBox);
    rangeLayout->setContentsMargins(0, 0, 0, 0);
    rangeLayout->setSpacing(6);
    auto* fromSpin = new QSpinBox(rangeBox);
    auto* toSpin = new QSpinBox(rangeBox);
    fromSpin->setRange(1, pageCount);
    toSpin->setRange(1, pageCount);
    fromSpin->setValue(1);
    toSpin->setValue(pageCount);
    rangeLayout->addWidget(makeStepper(fromSpin, rangeBox, 44, trKo("감소"), trKo("증가")));
    rangeLayout->addWidget(new QLabel(QStringLiteral("–"), rangeBox));
    rangeLayout->addWidget(makeStepper(toSpin, rangeBox, 44, trKo("감소"), trKo("증가")));
    rangeLayout->addStretch(1);
    form->addRow(trKo("쪽 지정:"), rangeBox);

    auto* reverseCheck = new QCheckBox(trKo("역순 인쇄"), controls);
    form->addRow(QString(), reverseCheck);

    auto* orientationCombo = new QComboBox(controls);
    orientationCombo->addItem(trKo("자동 (문서 방향)"), QStringLiteral("auto"));
    orientationCombo->addItem(trKo("세로"), QStringLiteral("portrait"));
    orientationCombo->addItem(trKo("가로"), QStringLiteral("landscape"));
    form->addRow(trKo("용지 방향:"), orientationCombo);

    auto* duplexCombo = new QComboBox(controls);
    duplexCombo->addItem(trKo("단면 인쇄"), QStringLiteral("simplex"));
    duplexCombo->addItem(trKo("양면 인쇄 (긴 쪽 넘김)"), QStringLiteral("long"));
    duplexCombo->addItem(trKo("양면 인쇄 (짧은 쪽 넘김)"), QStringLiteral("short"));
    const int duplexIdx = duplexCombo->findData(settings_.printDuplexMode());
    duplexCombo->setCurrentIndex(std::max(0, duplexIdx));
    form->addRow(trKo("인쇄 방식:"), duplexCombo);

    auto* copiesBox = new QWidget(controls);
    auto* copiesLayout = new QHBoxLayout(copiesBox);
    copiesLayout->setContentsMargins(0, 0, 0, 0);
    auto* copiesSpin = new QSpinBox(copiesBox);
    copiesSpin->setRange(1, 999);
    copiesSpin->setValue(1);
    copiesLayout->addWidget(makeStepper(copiesSpin, copiesBox, 56, trKo("감소"), trKo("증가")));
    copiesLayout->addStretch(1);
    form->addRow(trKo("매수:"), copiesBox);
    side->addLayout(form);
    side->addStretch(1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, controls);
    QPushButton* printBtn = buttons->addButton(trKo("인쇄"), QDialogButtonBox::AcceptRole);
    printBtn->setIcon(fluentIcon(QStringLiteral("print")));
    printBtn->setProperty("accent", true);
    printBtn->setDefault(true);
    if (auto* cancelBtn = buttons->button(QDialogButtonBox::Cancel)) {
        cancelBtn->setText(trKo("취소"));
    }
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    side->addWidget(buttons);

    auto* previewCard = new QFrame(&dlg);
    previewCard->setObjectName(QStringLiteral("printPreviewCard"));
    auto* previewColumn = new QVBoxLayout(previewCard);
    previewColumn->setContentsMargins(14, 14, 14, 14);
    previewColumn->setSpacing(10);

    auto* previewTitle = new QLabel(trKo("인쇄 미리보기"), previewCard);
    previewTitle->setProperty("role", QStringLiteral("cardTitle"));
    previewColumn->addWidget(previewTitle);

    auto* previewModeTabs = new QTabBar(previewCard);
    previewModeTabs->addTab(trKo("표준"));
    previewModeTabs->addTab(trKo("오버프린트"));
    previewColumn->addWidget(previewModeTabs);

    auto* previewWidget = new QPrintPreviewWidget(&previewPrinter, previewCard);
    previewWidget->setObjectName(QStringLiteral("printPreviewWidget"));
    previewWidget->setZoomMode(QPrintPreviewWidget::FitInView);
    previewColumn->addWidget(previewWidget, 1);

    layout->addWidget(controls);
    layout->addWidget(previewCard, 1);

    auto selectedPages = [&]() -> QVector<int> {
        QVector<int> pages;
        const QString mode = modeCombo->currentData().toString();
        if (mode == QStringLiteral("current")) {
            pages.append(std::clamp(curPage, 0, pageCount - 1));
        } else if (mode == QStringLiteral("range")) {
            const int start = std::clamp(fromSpin->value() - 1, 0, pageCount - 1);
            const int end = std::clamp(toSpin->value() - 1, start, pageCount - 1);
            for (int p = start; p <= end; ++p) {
                pages.append(p);
            }
        } else {
            for (int p = 0; p < pageCount; ++p) {
                pages.append(p);
            }
        }
        if (reverseCheck->isChecked()) {
            std::reverse(pages.begin(), pages.end());
        }
        return pages;
    };

    auto applyOptionsToPrinter = [&](QPrinter* pr, int copies) {
        const QString pName = printerCombo->currentData().toString();
        if (!pName.isEmpty()) {
            pr->setPrinterName(pName);
        }
        const QString mode = modeCombo->currentData().toString();
        if (mode == QStringLiteral("current")) {
            pr->setPrintRange(QPrinter::CurrentPage);
        } else if (mode == QStringLiteral("range")) {
            pr->setPrintRange(QPrinter::PageRange);
        } else {
            pr->setPrintRange(QPrinter::AllPages);
        }
        pr->setFromTo(fromSpin->value(), toSpin->value());
        pr->setPageOrder(reverseCheck->isChecked() ? QPrinter::LastPageFirst : QPrinter::FirstPageFirst);
        const QString duplex = duplexCombo->currentData().toString();
        if (duplex == QStringLiteral("long")) {
            pr->setDuplex(QPrinter::DuplexLongSide);
        } else if (duplex == QStringLiteral("short")) {
            pr->setDuplex(QPrinter::DuplexShortSide);
        } else {
            pr->setDuplex(QPrinter::DuplexNone);
        }
        pr->setCopyCount(std::max(1, copies));

        const QString orient = orientationCombo->currentData().toString();
        if (orient == QStringLiteral("landscape")) {
            pr->setPageOrientation(QPageLayout::Landscape);
        } else if (orient == QStringLiteral("portrait")) {
            pr->setPageOrientation(QPageLayout::Portrait);
        } else {
            const QVector<int> pages = selectedPages();
            if (!pages.isEmpty()) {
                const QSizeF sz = tab->canvas()->pageSize(pages.first());
                pr->setPageOrientation(
                    sz.width() > sz.height() ? QPageLayout::Landscape : QPageLayout::Portrait);
            }
        }
    };

    auto paintDocument = [&](QPrinter* targetPrinter, bool showProgress, bool overprintPreview) -> bool {
        const QVector<int> pages = selectedPages();
        if (pages.isEmpty()) {
            return false;
        }
        const QString orient = orientationCombo->currentData().toString();

        std::unique_ptr<QProgressDialog> progress;
        if (showProgress) {
            progress = std::make_unique<QProgressDialog>(
                trKo("인쇄용 페이지를 준비하는 중입니다…"),
                trKo("취소"),
                0,
                pages.size(),
                this);
            progress->setWindowTitle(trKo("인쇄"));
            progress->setMinimumDuration(0);
            progress->setWindowModality(Qt::WindowModal);
        }

        QPainter painter;
        if (!painter.begin(targetPrinter)) {
            if (progress) {
                progress->close();
            }
            QMessageBox::warning(
                this,
                trKo("인쇄 실패"),
                trKo("선택한 프린터에서 인쇄를 시작할 수 없습니다."));
            return false;
        }
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

        bool canceled = false;
        const bool doOverprint = overprintPreview && !showProgress;
        for (int i = 0; i < pages.size(); ++i) {
            if (progress) {
                if (progress->wasCanceled()) {
                    canceled = true;
                    break;
                }
                progress->setValue(i);
                progress->setLabelText(
                    trKo("인쇄 중 (%1 / %2 페이지)...").arg(i + 1).arg(pages.size()));
                QApplication::processEvents();
            }

            const int pageIdx = pages[i];
            const QSizeF ps = tab->canvas()->pageSize(pageIdx);
            const double pw = std::max(1.0, ps.width());
            const double ph = std::max(1.0, ps.height());

            if (i > 0) {
                if (orient == QStringLiteral("auto")) {
                    targetPrinter->setPageOrientation(
                        pw > ph ? QPageLayout::Landscape : QPageLayout::Portrait);
                }
                if (!targetPrinter->newPage()) {
                    canceled = true;
                    break;
                }
            }

            const QRectF printable(targetPrinter->pageRect(QPrinter::DevicePixel));
            const QRectF vp(painter.viewport());
            const QRectF targetArea = (vp.width() > 0.0 && vp.height() > 0.0)
                                          ? vp
                                          : QRectF(0.0, 0.0, printable.width(), printable.height());
            const double renderZoom = std::min({
                300.0 / 72.0,
                targetArea.width() / pw,
                targetArea.height() / ph,
            });
            QImage img;
            if (doOverprint) {
                const double ovZoom = std::min({renderZoom, 1.5, 1400.0 / std::max(pw, ph)});
                img = PdfBridge::instance().renderOverprintBgra(
                    pdfPath, pageIdx, static_cast<float>(std::max(0.2, ovZoom)), 1400);
            } else if (showProgress) {
                QEventLoop loop;
                QPointer<QEventLoop> loopPtr(&loop);
                QMetaObject::Connection cancelConn;
                if (progress) {
                    cancelConn = QObject::connect(progress.get(), &QProgressDialog::canceled, &loop, [&]() {
                        canceled = true;
                        if (loopPtr) loopPtr->quit();
                    });
                }
                auto result = std::make_shared<QImage>();
                auto done = std::make_shared<std::atomic<bool>>(false);
                const float rz = static_cast<float>(std::max(0.2, renderZoom));
                QThreadPool::globalInstance()->start([pdfPath, pageIdx, rz, result, done, loopPtr]() {
                    *result = PdfBridge::instance().renderBgra(pdfPath, pageIdx, rz, 4096);
                    done->store(true, std::memory_order_release);
                    if (qApp) {
                        QMetaObject::invokeMethod(qApp, [loopPtr]() {
                            if (loopPtr) loopPtr->quit();
                        }, Qt::QueuedConnection);
                    }
                });
                if (!done->load(std::memory_order_acquire) && !canceled) {
                    loop.exec();
                }
                if (cancelConn) QObject::disconnect(cancelConn);
                if (canceled || (progress && progress->wasCanceled())) {
                    canceled = true;
                    break;
                }
                img = *result;
            } else {
                img = PdfBridge::instance().renderBgra(
                    pdfPath,
                    pageIdx,
                    static_cast<float>(std::max(0.2, renderZoom)),
                    1600);
            }
            if (!img.isNull()) {
                const QSizeF scaledSz = QSizeF(img.size()).scaled(targetArea.size(), Qt::KeepAspectRatio);
                const QRectF destRect(
                    targetArea.left() + (targetArea.width() - scaledSz.width()) * 0.5,
                    targetArea.top() + (targetArea.height() - scaledSz.height()) * 0.5,
                    scaledSz.width(),
                    scaledSz.height());
                painter.drawImage(destRect, img);
            }
        }

        if (canceled) {
            targetPrinter->abort();
            painter.end();
            return false;
        }
        if (progress) {
            progress->setValue(pages.size());
        }
        painter.end();
        return true;
    };

    connect(previewWidget, &QPrintPreviewWidget::paintRequested, &dlg, [&](QPrinter* pr) {
        paintDocument(pr, false, previewModeTabs->currentIndex() == 1);
    });

    auto updateRangeState = [&]() {
        rangeBox->setEnabled(modeCombo->currentData().toString() == QStringLiteral("range"));
    };
    connect(modeCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dlg, [&](int) {
        updateRangeState();
    });
    connect(fromSpin, qOverload<int>(&QSpinBox::valueChanged), &dlg, [&](int val) {
        toSpin->setMinimum(val);
    });

    QTimer previewTimer(&dlg);
    previewTimer.setSingleShot(true);
    previewTimer.setInterval(80);
    connect(&previewTimer, &QTimer::timeout, &dlg, [&]() {
        applyOptionsToPrinter(&previewPrinter, 1);
        previewWidget->updatePreview();
    });
    auto schedulePreview = [&]() { previewTimer.start(); };

    connect(printerCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dlg, schedulePreview);
    connect(modeCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dlg, schedulePreview);
    connect(fromSpin, qOverload<int>(&QSpinBox::valueChanged), &dlg, schedulePreview);
    connect(toSpin, qOverload<int>(&QSpinBox::valueChanged), &dlg, schedulePreview);
    connect(reverseCheck, &QCheckBox::toggled, &dlg, schedulePreview);
    connect(orientationCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dlg, schedulePreview);
    connect(duplexCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dlg, schedulePreview);
    connect(previewModeTabs, &QTabBar::currentChanged, &dlg, schedulePreview);
    connect(copiesSpin, qOverload<int>(&QSpinBox::valueChanged), &dlg, schedulePreview);

    updateRangeState();
    previewTimer.start(0);

    applyWindowDarkTitleBar(&dlg, darkTheme_);
    if (dlg.exec() != QDialog::Accepted) {
        return;
    }

    const QString chosenDuplex = duplexCombo->currentData().toString();
    if (!smokeMode_) {
        settings_.setPrintDuplexMode(chosenDuplex);
    }

    QPrinter finalPrinter(QPrinter::HighResolution);
    initPrinter(&finalPrinter, chosenDuplex);
    applyOptionsToPrinter(&finalPrinter, copiesSpin->value());
    if (paintDocument(&finalPrinter, true, false)) {
        statusBar()->showMessage(
            trKo("인쇄 작업을 전송했습니다 (%1페이지).").arg(selectedPages().size()), 4000);
    } else {
        statusBar()->showMessage(trKo("인쇄가 취소되었습니다."), 3000);
    }
}

