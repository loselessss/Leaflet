#include "windows_save_dialog.h"

#include "fluent_theme.h"
#include "i18n.h"

#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QDialog>
#include <QDir>
#include <QEvent>
#include <QEventLoop>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPalette>
#include <QPushButton>
#include <QVBoxLayout>
#include <QWidget>

#ifdef _WIN32
#include <windows.h>
#include <dwmapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <atomic>
#include <functional>
#endif

namespace {

#ifdef _WIN32

constexpr DWORD kSaveOptionsBtnId = 0x534F; // 'SO'

QString formatSaveOptionsButtonLabel(const SavePdfOptions& opts, bool expanded) {
    const int n = opts.activeCount();
    if (expanded) {
        return n > 0
                   ? trKo("저장 옵션 (%1개 적용) ▴").arg(n)
                   : trKo("저장 옵션 ▴");
    }
    return n > 0
               ? trKo("저장 옵션 (%1개 적용) ▾").arg(n)
               : trKo("저장 옵션 ▾");
}

struct FindBtnContext {
    std::wstring exactLabel;
    std::wstring prefix;
    HWND found = nullptr;
};

BOOL CALLBACK enumSaveBtnProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<FindBtnContext*>(lParam);
    if (!ctx || !IsWindowVisible(hwnd)) return TRUE;
    wchar_t cls[64]{};
    GetClassNameW(hwnd, cls, 64);
    if (_wcsicmp(cls, L"Button") != 0) return TRUE;
    wchar_t text[256]{};
    GetWindowTextW(hwnd, text, 256);
    if (text[0] == L'\0') return TRUE;
    if ((!ctx->exactLabel.empty() && ctx->exactLabel == text) ||
        (!ctx->prefix.empty() && std::wstring(text).rfind(ctx->prefix, 0) == 0)) {
        ctx->found = hwnd;
        return FALSE;
    }
    return TRUE;
}

RECT findSaveOptionsButtonRect(HWND dlgHwnd, const std::wstring& exactLabel) {
    RECT rc{};
    if (dlgHwnd && IsWindow(dlgHwnd)) {
        FindBtnContext ctx;
        ctx.exactLabel = exactLabel;
        ctx.prefix = trKo("저장 옵션").toStdWString();
        EnumChildWindows(dlgHwnd, enumSaveBtnProc, reinterpret_cast<LPARAM>(&ctx));
        if (ctx.found && GetWindowRect(ctx.found, &rc)) {
            return rc;
        }
    }
    POINT pt{};
    GetCursorPos(&pt);
    rc.left = pt.x - 60;
    rc.right = pt.x + 60;
    rc.top = pt.y - 14;
    rc.bottom = pt.y + 14;
    return rc;
}

class FlyoutDismissFilter final : public QObject {
public:
    std::function<void(bool byKey)> onDismiss;
    bool dismissed = false;

    explicit FlyoutDismissFilter(QObject* parent, std::function<void(bool byKey)> cb)
        : QObject(parent), onDismiss(std::move(cb)) {}

    bool eventFilter(QObject* obj, QEvent* ev) override {
        if (dismissed) return QObject::eventFilter(obj, ev);
        if (ev->type() == QEvent::WindowDeactivate) {
            dismissed = true;
            if (onDismiss) onDismiss(false);
            return false;
        }
        if (ev->type() == QEvent::KeyPress) {
            const auto* ke = static_cast<QKeyEvent*>(ev);
            if (ke->key() == Qt::Key_Escape ||
                ke->key() == Qt::Key_Return ||
                ke->key() == Qt::Key_Enter) {
                dismissed = true;
                if (onDismiss) onDismiss(true);
                return true;
            }
        }
        return QObject::eventFilter(obj, ev);
    }
};

void showSaveOptionsFlyout(
    HWND dlgHwnd,
    HWND parentHwnd,
    IFileDialogCustomize* pfdc,
    SavePdfOptions& opts,
    bool sourceEncrypted,
    bool& outDismissedByKey) {
    outDismissedByKey = false;
    const bool darkTheme = QApplication::palette().color(QPalette::Window).lightness() < 128;

    const std::wstring collapsedBefore = formatSaveOptionsButtonLabel(opts, false).toStdWString();
    const RECT btnRect = findSaveOptionsButtonRect(dlgHwnd, collapsedBefore);

    if (pfdc) {
        const std::wstring expLabel = formatSaveOptionsButtonLabel(opts, true).toStdWString();
        pfdc->SetControlLabel(kSaveOptionsBtnId, expLabel.c_str());
    }

    QDialog flyout(nullptr, Qt::Dialog | Qt::FramelessWindowHint);
    flyout.setObjectName(QStringLiteral("saveOptionsFlyoutWindow"));
    flyout.setModal(false);

    const QString bg = darkTheme ? QStringLiteral("#2b2b2b") : QStringLiteral("#ffffff");
    const QString border = darkTheme ? QStringLiteral("#454545") : QStringLiteral("#d0d0d0");
    const QString fg = darkTheme ? QStringLiteral("#f2f2f2") : QStringLiteral("#1f1f1f");
    const QString subFg = darkTheme ? QStringLiteral("#a8a8a8") : QStringLiteral("#616161");
    const QString btnBg = darkTheme ? QStringLiteral("#333333") : QStringLiteral("#f5f5f5");
    const QString btnBorder = darkTheme ? QStringLiteral("#505050") : QStringLiteral("#d1d1d1");
    const QString btnHover = darkTheme ? QStringLiteral("#3f3f3f") : QStringLiteral("#eaeaea");
    const QString disBg = darkTheme ? QStringLiteral("#262626") : QStringLiteral("#f3f3f3");
    const QString disBorder = darkTheme ? QStringLiteral("#383838") : QStringLiteral("#e2e2e2");
    const QString disFg = darkTheme ? QStringLiteral("#6e6e6e") : QStringLiteral("#a0a0a0");

    flyout.setStyleSheet(QStringLiteral(
        "QDialog#saveOptionsFlyoutWindow { background: %1; }"
        "QFrame#saveOptionsFlyout { background: %1; border: 1px solid %2; border-radius: 8px; }"
        "QFrame#saveOptionsFlyout QCheckBox { color: %3; spacing: 7px; }"
        "QFrame#saveOptionsFlyout QCheckBox:disabled { color: %9; }"
        "QFrame#saveOptionsFlyout QLabel { color: %4; }"
        "QFrame#saveOptionsFlyout QLabel:disabled { color: %9; }"
        "QFrame#saveOptionsFlyout QLineEdit {"
        "  background: %5; border: 1px solid %6; border-radius: 4px;"
        "  padding: 3px 6px; color: %3; min-height: 22px;"
        "}"
        "QFrame#saveOptionsFlyout QLineEdit:focus { border-color: #0f6cbd; }"
        "QFrame#saveOptionsFlyout QPushButton[dpiChip=\"true\"] {"
        "  background: %5; border: 1px solid %6; border-radius: 5px; color: %3;"
        "  padding: 4px 10px; min-height: 22px;"
        "}"
        "QFrame#saveOptionsFlyout QPushButton[dpiChip=\"true\"]:hover { background: %7; }"
        "QFrame#saveOptionsFlyout QPushButton[dpiChip=\"true\"]:checked {"
        "  background: #0f6cbd; border-color: #0f6cbd; color: #ffffff; font-weight: 600;"
        "}"
        "QFrame#saveOptionsFlyout QPushButton[dpiChip=\"true\"]:disabled {"
        "  background: %8; border-color: %10; color: %9;"
        "}")
        .arg(bg, border, fg, subFg, btnBg, btnBorder, btnHover, disBg, disFg, disBorder));

    auto* outer = new QVBoxLayout(&flyout);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    auto* card = new QFrame(&flyout);
    card->setObjectName(QStringLiteral("saveOptionsFlyout"));
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(7);

    auto* rmMeta = new QCheckBox(trKo("문서 메타데이터 제거 (작성자·제목·날짜 등)"), card);
    rmMeta->setChecked(opts.removeMetadata);
    auto* rmEdit = new QCheckBox(trKo("편집 데이터 정리 (보조 편집 정보 제거)"), card);
    rmEdit->setChecked(opts.removeEditingData);
    auto* rmAi = new QCheckBox(trKo("Illustrator 편집 사본 분리 (수정한 PDF 내용 기준)"), card);
    rmAi->setChecked(opts.illustratorCompatible);
    auto* pdfaCheck = new QCheckBox(trKo("PDF/A-2b 보존 표준으로 저장 (장기 보관용)"), card);
    pdfaCheck->setChecked(opts.savePdfA);
    auto* rasterCheck = new QCheckBox(trKo("이미지 PDF로 저장 (텍스트·객체 수정 불가)"), card);
    rasterCheck->setChecked(opts.rasterize);

    auto* dpiRowWidget = new QWidget(card);
    dpiRowWidget->setToolTip(trKo("이미지 PDF로 저장을 선택하면 해상도를 설정할 수 있습니다."));
    auto* dpiRow = new QHBoxLayout(dpiRowWidget);
    dpiRow->setContentsMargins(24, 2, 0, 0);
    dpiRow->setSpacing(6);
    auto* dpiLabel = new QLabel(trKo("이미지 해상도"), dpiRowWidget);
    dpiRow->addWidget(dpiLabel);

    auto* dpiGroup = new QButtonGroup(dpiRowWidget);
    dpiGroup->setExclusive(true);
    auto makeDpiBtn = [&](const QString& label, int dpi) {
        auto* btn = new QPushButton(label, dpiRowWidget);
        btn->setProperty("dpiChip", true);
        btn->setCheckable(true);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setChecked(opts.rasterizeDpi == dpi);
        dpiGroup->addButton(btn, dpi);
        dpiRow->addWidget(btn);
        return btn;
    };
    makeDpiBtn(QStringLiteral("72 DPI"), 72);
    makeDpiBtn(QStringLiteral("150 DPI"), 150);
    makeDpiBtn(QStringLiteral("200 DPI"), 200);
    makeDpiBtn(QStringLiteral("300 DPI"), 300);
    auto* origBtn = makeDpiBtn(trKo("원본"), 0);
    origBtn->setToolTip(trKo("페이지 내 원본 이미지 해상도 유지 (벡터 페이지는 300 DPI)"));
    if (!dpiGroup->checkedButton()) {
        if (auto* defBtn = dpiGroup->button(200)) defBtn->setChecked(true);
    }
    dpiRow->addStretch(1);
    dpiRowWidget->setEnabled(opts.rasterize);

    auto* sep = new QFrame(card);
    sep->setFrameShape(QFrame::HLine);
    sep->setFixedHeight(1);
    sep->setStyleSheet(QStringLiteral("background: %1; border: 0; margin: 2px 0;").arg(border));

    auto* sep2 = new QFrame(card);
    sep2->setFrameShape(QFrame::HLine);
    sep2->setFixedHeight(1);
    sep2->setStyleSheet(QStringLiteral("background: %1; border: 0; margin: 2px 0;").arg(border));

    auto* encryptCheck = new QCheckBox(trKo("AES-256 암호 보호 설정"), card);
    encryptCheck->setObjectName(QStringLiteral("saveOptEncryptCheck"));
    encryptCheck->setChecked(opts.securityAction == QLatin1String("encrypt"));

    auto* secBox = new QWidget(card);
    secBox->setObjectName(QStringLiteral("saveOptSecurityBox"));
    auto* secLayout = new QVBoxLayout(secBox);
    secLayout->setContentsMargins(24, 2, 0, 2);
    secLayout->setSpacing(6);

    auto* pwForm = new QFormLayout();
    pwForm->setContentsMargins(0, 0, 0, 0);
    pwForm->setHorizontalSpacing(8);
    pwForm->setVerticalSpacing(5);
    auto* userPwEdit = new QLineEdit(secBox);
    userPwEdit->setEchoMode(QLineEdit::Password);
    userPwEdit->setText(opts.userPassword);
    userPwEdit->setPlaceholderText(trKo("문서를 열 때 입력할 암호 (선택)"));
    auto* ownerPwEdit = new QLineEdit(secBox);
    ownerPwEdit->setEchoMode(QLineEdit::Password);
    ownerPwEdit->setText(opts.ownerPassword);
    ownerPwEdit->setPlaceholderText(trKo("권한 변경·편집용 암호 (선택)"));
    pwForm->addRow(trKo("열람 암호"), userPwEdit);
    pwForm->addRow(trKo("권한 암호"), ownerPwEdit);
    secLayout->addLayout(pwForm);

    auto* showPwChk = new QCheckBox(trKo("암호 표시"), secBox);
    secLayout->addWidget(showPwChk);
    QObject::connect(showPwChk, &QCheckBox::toggled, &flyout, [userPwEdit, ownerPwEdit](bool on) {
        const auto mode = on ? QLineEdit::Normal : QLineEdit::Password;
        userPwEdit->setEchoMode(mode);
        ownerPwEdit->setEchoMode(mode);
    });

    auto* permGrid = new QGridLayout();
    permGrid->setContentsMargins(0, 2, 0, 0);
    permGrid->setHorizontalSpacing(14);
    permGrid->setVerticalSpacing(4);
    auto* allowPrintChk = new QCheckBox(trKo("인쇄 허용"), secBox);
    allowPrintChk->setChecked(opts.allowPrint);
    auto* allowCopyChk = new QCheckBox(trKo("텍스트·이미지 복사 허용"), secBox);
    allowCopyChk->setChecked(opts.allowCopy);
    auto* allowModifyChk = new QCheckBox(trKo("문서 편집 허용"), secBox);
    allowModifyChk->setChecked(opts.allowModify);
    auto* allowAnnotateChk = new QCheckBox(trKo("주석·양식 입력 허용"), secBox);
    allowAnnotateChk->setChecked(opts.allowAnnotate);
    permGrid->addWidget(allowPrintChk, 0, 0);
    permGrid->addWidget(allowCopyChk, 0, 1);
    permGrid->addWidget(allowModifyChk, 1, 0);
    permGrid->addWidget(allowAnnotateChk, 1, 1);
    secLayout->addLayout(permGrid);
    secBox->setVisible(encryptCheck->isChecked());

    QCheckBox* decryptCheck = nullptr;
    if (sourceEncrypted) {
        decryptCheck = new QCheckBox(trKo("기존 PDF 암호 해제 (암호 없이 저장)"), card);
        decryptCheck->setObjectName(QStringLiteral("saveOptDecryptCheck"));
        decryptCheck->setChecked(opts.securityAction == QLatin1String("decrypt"));
    }

    layout->addWidget(rmMeta);
    layout->addWidget(rmEdit);
    layout->addWidget(rmAi);
    layout->addWidget(sep);
    layout->addWidget(pdfaCheck);
    layout->addWidget(rasterCheck);
    layout->addWidget(dpiRowWidget);
    layout->addWidget(sep2);
    layout->addWidget(encryptCheck);
    layout->addWidget(secBox);
    if (decryptCheck) layout->addWidget(decryptCheck);
    outer->addWidget(card);

    auto syncLiveOptions = [&]() {
        opts.removeMetadata = rmMeta->isChecked();
        opts.removeEditingData = rmEdit->isChecked();
        opts.illustratorCompatible = rmAi->isChecked();
        opts.savePdfA = pdfaCheck->isChecked();
        opts.rasterize = rasterCheck->isChecked();
        const int checkedDpi = dpiGroup->checkedId();
        if (checkedDpi >= 0) opts.rasterizeDpi = checkedDpi;
        if (encryptCheck->isChecked()) {
            opts.securityAction = QStringLiteral("encrypt");
        } else if (decryptCheck && decryptCheck->isChecked()) {
            opts.securityAction = QStringLiteral("decrypt");
        } else {
            opts.securityAction.clear();
        }
        opts.userPassword = userPwEdit->text();
        opts.ownerPassword = ownerPwEdit->text();
        opts.allowPrint = allowPrintChk->isChecked();
        opts.allowCopy = allowCopyChk->isChecked();
        opts.allowModify = allowModifyChk->isChecked();
        opts.allowAnnotate = allowAnnotateChk->isChecked();
        if (pfdc) {
            const std::wstring expLabel = formatSaveOptionsButtonLabel(opts, true).toStdWString();
            pfdc->SetControlLabel(kSaveOptionsBtnId, expLabel.c_str());
        }
    };

    const HWND subHwnd = reinterpret_cast<HWND>(flyout.winId());
    auto repositionFlyout = [&]() {
        flyout.ensurePolished();
        flyout.adjustSize();
        RECT flyRc{};
        GetWindowRect(subHwnd, &flyRc);
        const int physW = std::max(1L, flyRc.right - flyRc.left);
        const int physH = std::max(1L, flyRc.bottom - flyRc.top);

        POINT anchorPt{btnRect.left, btnRect.bottom};
        HMONITOR hMon = MonitorFromPoint(anchorPt, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        int physX = btnRect.left;
        int physY = btnRect.bottom + 4;
        if (GetMonitorInfoW(hMon, &mi)) {
            if (physX + physW > mi.rcWork.right - 8) {
                physX = mi.rcWork.right - physW - 8;
            }
            if (physX < mi.rcWork.left + 8) {
                physX = mi.rcWork.left + 8;
            }
            if (physY + physH > mi.rcWork.bottom - 8 && btnRect.top - physH - 4 >= mi.rcWork.top + 8) {
                physY = btnRect.top - physH - 4;
            }
        }
        SetWindowPos(subHwnd, HWND_TOP, physX, physY, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
    };

    QObject::connect(rmMeta, &QCheckBox::toggled, &flyout, syncLiveOptions);
    QObject::connect(rmEdit, &QCheckBox::toggled, &flyout, syncLiveOptions);
    QObject::connect(rmAi, &QCheckBox::toggled, &flyout, syncLiveOptions);
    QObject::connect(pdfaCheck, &QCheckBox::toggled, &flyout, [&](bool on) {
        if (on && encryptCheck->isChecked()) {
            encryptCheck->setChecked(false);
        }
        syncLiveOptions();
    });
    QObject::connect(rasterCheck, &QCheckBox::toggled, &flyout, [&](bool on) {
        dpiRowWidget->setEnabled(on);
        syncLiveOptions();
    });
    QObject::connect(dpiGroup, &QButtonGroup::idClicked, &flyout, [&](int) {
        syncLiveOptions();
    });
    QObject::connect(encryptCheck, &QCheckBox::toggled, &flyout, [&](bool on) {
        if (on) {
            if (pdfaCheck->isChecked()) pdfaCheck->setChecked(false);
            if (decryptCheck && decryptCheck->isChecked()) decryptCheck->setChecked(false);
        }
        secBox->setVisible(on);
        syncLiveOptions();
        if (flyout.isVisible()) {
            repositionFlyout();
            if (on) userPwEdit->setFocus();
        }
    });
    if (decryptCheck) {
        QObject::connect(decryptCheck, &QCheckBox::toggled, &flyout, [&](bool on) {
            if (on && encryptCheck->isChecked()) encryptCheck->setChecked(false);
            syncLiveOptions();
        });
    }
    QObject::connect(userPwEdit, &QLineEdit::textChanged, &flyout, [&](const QString&) { syncLiveOptions(); });
    QObject::connect(ownerPwEdit, &QLineEdit::textChanged, &flyout, [&](const QString&) { syncLiveOptions(); });
    QObject::connect(allowPrintChk, &QCheckBox::toggled, &flyout, syncLiveOptions);
    QObject::connect(allowCopyChk, &QCheckBox::toggled, &flyout, syncLiveOptions);
    QObject::connect(allowModifyChk, &QCheckBox::toggled, &flyout, syncLiveOptions);
    QObject::connect(allowAnnotateChk, &QCheckBox::toggled, &flyout, syncLiveOptions);

    flyout.ensurePolished();
    flyout.adjustSize();
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif
    const DWORD cornerPref = DWMWCP_ROUND;
    DwmSetWindowAttribute(subHwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &cornerPref, sizeof(cornerPref));
    if (dlgHwnd && IsWindow(dlgHwnd)) {
        SetWindowLongPtrW(subHwnd, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(dlgHwnd));
    }

    QEventLoop loop;
    auto* filter = new FlyoutDismissFilter(&flyout, [&](bool byKey) {
        outDismissedByKey = byKey;
        loop.quit();
    });
    flyout.installEventFilter(filter);

    flyout.show();
    repositionFlyout();
    flyout.activateWindow();
    flyout.setFocus(Qt::PopupFocusReason);

    loop.exec();
    flyout.hide();

    if (pfdc) {
        const std::wstring colLabel = formatSaveOptionsButtonLabel(opts, false).toStdWString();
        pfdc->SetControlLabel(kSaveOptionsBtnId, colLabel.c_str());
    }
    if (parentHwnd && IsWindow(parentHwnd)) {
        EnableWindow(parentHwnd, FALSE);
    }
    if (outDismissedByKey && dlgHwnd && IsWindow(dlgHwnd)) {
        SetForegroundWindow(dlgHwnd);
    }
}

class SaveDialogEventHandler final : public IFileDialogEvents, public IFileDialogControlEvents {
public:
    SaveDialogEventHandler(IFileSaveDialog* dlg, HWND parentHwnd, SavePdfOptions* opts, bool sourceEncrypted)
        : dlg_(dlg), parentHwnd_(parentHwnd), opts_(opts), sourceEncrypted_(sourceEncrypted) {}

    // IUnknown
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IFileDialogEvents) {
            *ppv = static_cast<IFileDialogEvents*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == IID_IFileDialogControlEvents) {
            *ppv = static_cast<IFileDialogControlEvents*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    IFACEMETHODIMP_(ULONG) AddRef() override {
        return static_cast<ULONG>(ref_.fetch_add(1, std::memory_order_relaxed) + 1);
    }

    IFACEMETHODIMP_(ULONG) Release() override {
        const LONG r = ref_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (r == 0) delete this;
        return static_cast<ULONG>(r);
    }

    // IFileDialogEvents
    IFACEMETHODIMP OnFileOk(IFileDialog*) override { return S_OK; }
    IFACEMETHODIMP OnFolderChanging(IFileDialog*, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP OnFolderChange(IFileDialog*) override { return S_OK; }
    IFACEMETHODIMP OnSelectionChange(IFileDialog*) override { return S_OK; }
    IFACEMETHODIMP OnShareViolation(IFileDialog*, IShellItem*, FDE_SHAREVIOLATION_RESPONSE*) override {
        return E_NOTIMPL;
    }
    IFACEMETHODIMP OnTypeChange(IFileDialog*) override { return S_OK; }
    IFACEMETHODIMP OnOverwrite(IFileDialog*, IShellItem*, FDE_OVERWRITE_RESPONSE*) override {
        return E_NOTIMPL;
    }

    // IFileDialogControlEvents
    IFACEMETHODIMP OnItemSelected(IFileDialogCustomize*, DWORD, DWORD) override { return S_OK; }

    IFACEMETHODIMP OnButtonClicked(IFileDialogCustomize* pfdc, DWORD dwIDCtl) override {
        if (dwIDCtl != kSaveOptionsBtnId || !dlg_ || !opts_) return S_OK;
        if (flyoutOpen_) return S_OK;
        const ULONGLONG now = GetTickCount64();
        if (lastFlyoutCloseTick_ != 0 && (now - lastFlyoutCloseTick_) < 250) {
            return S_OK;
        }
        HWND dlgHwnd = nullptr;
        IOleWindow* oleWin = nullptr;
        if (SUCCEEDED(dlg_->QueryInterface(IID_IOleWindow, reinterpret_cast<void**>(&oleWin))) && oleWin) {
            oleWin->GetWindow(&dlgHwnd);
            oleWin->Release();
        }
        flyoutOpen_ = true;
        bool byKey = false;
        showSaveOptionsFlyout(dlgHwnd, parentHwnd_, pfdc, *opts_, sourceEncrypted_, byKey);
        flyoutOpen_ = false;
        lastFlyoutCloseTick_ = GetTickCount64();
        return S_OK;
    }

    IFACEMETHODIMP OnCheckButtonToggled(IFileDialogCustomize*, DWORD, BOOL) override { return S_OK; }
    IFACEMETHODIMP OnControlActivating(IFileDialogCustomize*, DWORD) override { return S_OK; }

private:
    ~SaveDialogEventHandler() = default;

    std::atomic<LONG> ref_{1};
    IFileSaveDialog* dlg_ = nullptr;
    HWND parentHwnd_ = nullptr;
    SavePdfOptions* opts_ = nullptr;
    bool sourceEncrypted_ = false;
    bool flyoutOpen_ = false;
    ULONGLONG lastFlyoutCloseTick_ = 0;
};

#endif // _WIN32

} // namespace

SaveAsDialogResult showWindowsSavePdfDialog(
    QWidget* parent,
    const QString& title,
    const QString& initialPath,
    bool allowOptions,
    bool sourceEncrypted) {
    SaveAsDialogResult out;

#ifdef _WIN32
    const HRESULT initHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool needUninit = (initHr == S_OK || initHr == S_FALSE);

    IFileSaveDialog* dlg = nullptr;
    HRESULT hr = CoCreateInstance(
        CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER,
        IID_IFileSaveDialog, reinterpret_cast<void**>(&dlg));
    if (SUCCEEDED(hr) && dlg) {
        const std::wstring wTitle = title.toStdWString();
        dlg->SetTitle(wTitle.c_str());

        const COMDLG_FILTERSPEC filter{L"PDF (*.pdf)", L"*.pdf"};
        dlg->SetFileTypes(1, &filter);
        dlg->SetFileTypeIndex(1);
        dlg->SetDefaultExtension(L"pdf");

        DWORD fos = 0;
        dlg->GetOptions(&fos);
        dlg->SetOptions(fos | FOS_OVERWRITEPROMPT | FOS_PATHMUSTEXIST | FOS_FORCEFILESYSTEM | FOS_NOREADONLYRETURN);

        if (!initialPath.isEmpty()) {
            const QFileInfo fi(initialPath);
            const QString dirNative = QDir::toNativeSeparators(fi.absolutePath());
            if (!dirNative.isEmpty()) {
                IShellItem* folder = nullptr;
                if (SUCCEEDED(SHCreateItemFromParsingName(
                        dirNative.toStdWString().c_str(), nullptr,
                        IID_IShellItem, reinterpret_cast<void**>(&folder))) && folder) {
                    dlg->SetFolder(folder);
                    folder->Release();
                }
            }
            const QString fileName = fi.fileName();
            if (!fileName.isEmpty()) {
                dlg->SetFileName(fileName.toStdWString().c_str());
            }
        }

        HWND parentHwnd = nullptr;
        if (parent) {
            if (QWidget* top = parent->window()) {
                parentHwnd = reinterpret_cast<HWND>(top->winId());
            }
        }

        SaveDialogEventHandler* events = nullptr;
        DWORD cookie = 0;
        if (allowOptions) {
            IFileDialogCustomize* customize = nullptr;
            if (SUCCEEDED(dlg->QueryInterface(IID_IFileDialogCustomize,
                                              reinterpret_cast<void**>(&customize))) && customize) {
                const std::wstring btnLabel = formatSaveOptionsButtonLabel(out.options, false).toStdWString();
                customize->AddPushButton(kSaveOptionsBtnId, btnLabel.c_str());
                customize->Release();
            }
            events = new SaveDialogEventHandler(dlg, parentHwnd, &out.options, sourceEncrypted);
            if (FAILED(dlg->Advise(static_cast<IFileDialogEvents*>(events), &cookie))) {
                events->Release();
                events = nullptr;
            }
        }

        const HRESULT showHr = dlg->Show(parentHwnd);
        if (events) {
            dlg->Unadvise(cookie);
            events->Release();
        }
        if (SUCCEEDED(showHr)) {
            IShellItem* item = nullptr;
            if (SUCCEEDED(dlg->GetResult(&item)) && item) {
                PWSTR pszPath = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &pszPath)) && pszPath) {
                    QString dest = QString::fromWCharArray(pszPath);
                    CoTaskMemFree(pszPath);
                    if (!dest.isEmpty() && !dest.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive)) {
                        dest += QStringLiteral(".pdf");
                    }
                    out.accepted = !dest.isEmpty();
                    out.filePath = dest;
                }
                item->Release();
            }
        }
        dlg->Release();
        if (needUninit) CoUninitialize();
        return out;
    }

    if (needUninit) CoUninitialize();
#endif // _WIN32

    // Fallback if COM dialog creation fails.
    QString dest = QFileDialog::getSaveFileName(parent, title, initialPath, QStringLiteral("PDF (*.pdf)"));
    if (dest.isEmpty()) return out;
    if (!dest.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive)) {
        dest += QStringLiteral(".pdf");
    }
    out.accepted = true;
    out.filePath = dest;
    return out;
}
