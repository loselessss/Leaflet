#include "windows_share.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QWidget>

#ifdef _WIN32
#include <windows.h>
#include <objbase.h>
#include <roapi.h>
#include <shobjidl_core.h>
#include <windows.applicationmodel.datatransfer.h>
#include <windows.foundation.collections.h>
#include <windows.storage.h>
#include <wrl/client.h>
#include <wrl/event.h>
#include <wrl/implements.h>
#include <wrl/wrappers/corewrappers.h>
#include <string>

namespace {

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Make;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;
using Microsoft::WRL::WinRtClassicComMix;
using Microsoft::WRL::Wrappers::HStringReference;

namespace AData = ABI::Windows::ApplicationModel::DataTransfer;
namespace AColl = ABI::Windows::Foundation::Collections;
namespace AFound = ABI::Windows::Foundation;
namespace AStor = ABI::Windows::Storage;

using StorageItemIteratorIface = AColl::IIterator<AStor::IStorageItem*>;
using StorageItemIterableIface = AColl::IIterable<AStor::IStorageItem*>;
using DataRequestedHandler =
    AFound::ITypedEventHandler<AData::DataTransferManager*, AData::DataRequestedEventArgs*>;
using StorageFileAsyncOp = AFound::IAsyncOperation<AStor::StorageFile*>;
using StorageFileCompletedHandler = AFound::IAsyncOperationCompletedHandler<AStor::StorageFile*>;

class SingleStorageItemIterator final
    : public RuntimeClass<RuntimeClassFlags<WinRtClassicComMix>, StorageItemIteratorIface> {
public:
    explicit SingleStorageItemIterator(ComPtr<AStor::IStorageItem> item)
        : item_(std::move(item))
        , hasCurrent_(item_ != nullptr) {}

    IFACEMETHODIMP get_Current(AStor::IStorageItem** current) override {
        if (!current) return E_POINTER;
        *current = nullptr;
        if (!hasCurrent_ || !item_) return E_BOUNDS;
        return item_.CopyTo(current);
    }

    IFACEMETHODIMP get_HasCurrent(boolean* hasCurrent) override {
        if (!hasCurrent) return E_POINTER;
        *hasCurrent = hasCurrent_ ? TRUE : FALSE;
        return S_OK;
    }

    IFACEMETHODIMP MoveNext(boolean* hasCurrent) override {
        if (!hasCurrent) return E_POINTER;
        hasCurrent_ = false;
        *hasCurrent = FALSE;
        return S_OK;
    }

    IFACEMETHODIMP GetMany(
        unsigned int capacity,
        AStor::IStorageItem** value,
        unsigned int* actual) override {
        if (!actual) return E_POINTER;
        *actual = 0;
        if (capacity == 0 || !value || !hasCurrent_ || !item_) return S_OK;
        const HRESULT hr = item_.CopyTo(&value[0]);
        if (FAILED(hr)) return hr;
        hasCurrent_ = false;
        *actual = 1;
        return S_OK;
    }

private:
    ComPtr<AStor::IStorageItem> item_;
    bool hasCurrent_ = false;
};

class SingleStorageItemIterable final
    : public RuntimeClass<RuntimeClassFlags<WinRtClassicComMix>, StorageItemIterableIface> {
public:
    explicit SingleStorageItemIterable(ComPtr<AStor::IStorageItem> item)
        : item_(std::move(item)) {}

    IFACEMETHODIMP First(StorageItemIteratorIface** first) override {
        if (!first) return E_POINTER;
        *first = nullptr;
        ComPtr<SingleStorageItemIterator> it = Make<SingleStorageItemIterator>(item_);
        if (!it) return E_OUTOFMEMORY;
        return it.CopyTo(first);
    }

private:
    ComPtr<AStor::IStorageItem> item_;
};

struct ShareRegistration {
    ComPtr<AData::IDataTransferManager> manager;
    EventRegistrationToken token{};
};

QHash<quintptr, ShareRegistration>& shareRegistrations() {
    static QHash<quintptr, ShareRegistration> map;
    static bool hookInstalled = false;
    if (!hookInstalled && QCoreApplication::instance()) {
        hookInstalled = true;
        QObject::connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, []() {
            for (auto it = map.begin(); it != map.end(); ++it) {
                if (it.value().manager) {
                    it.value().manager->remove_DataRequested(it.value().token);
                }
            }
            map.clear();
        });
    }
    return map;
}

void removeRegistration(HWND hwnd) {
    auto& map = shareRegistrations();
    const quintptr key = reinterpret_cast<quintptr>(hwnd);
    auto it = map.find(key);
    if (it != map.end()) {
        if (it.value().manager) {
            it.value().manager->remove_DataRequested(it.value().token);
        }
        map.erase(it);
    }
}

void setError(QString* errorOut, const QString& message) {
    if (errorOut) {
        *errorOut = message;
    }
}

} // namespace

bool showWindowsShareUiForFile(
    QWidget* parentWindow,
    const QString& filePath,
    QString* errorOut) {
    const QFileInfo fi(filePath);
    if (filePath.isEmpty() || !fi.exists() || !fi.isFile()) {
        setError(errorOut, QStringLiteral("File does not exist."));
        return false;
    }

    QWidget* top = parentWindow ? parentWindow->window() : nullptr;
    if (!top) {
        setError(errorOut, QStringLiteral("No parent window available for Windows Share."));
        return false;
    }
    const HWND hwnd = reinterpret_cast<HWND>(top->winId());
    if (!hwnd || !IsWindow(hwnd)) {
        setError(errorOut, QStringLiteral("Invalid window handle for Windows Share."));
        return false;
    }

    const HRESULT roHr = RoInitialize(RO_INIT_SINGLETHREADED);
    if (FAILED(roHr) && roHr != RPC_E_CHANGED_MODE) {
        setError(errorOut, QStringLiteral("Failed to initialize Windows Runtime (0x%1).")
                               .arg(static_cast<quint32>(roHr), 8, 16, QLatin1Char('0')));
        return false;
    }

    ComPtr<IDataTransferManagerInterop> interop;
    HRESULT hr = RoGetActivationFactory(
        HStringReference(RuntimeClass_Windows_ApplicationModel_DataTransfer_DataTransferManager).Get(),
        IID_PPV_ARGS(&interop));
    if (FAILED(hr) || !interop) {
        setError(errorOut, QStringLiteral("Windows Share is not available on this system."));
        return false;
    }

    ComPtr<AData::IDataTransferManager> dtm;
    hr = interop->GetForWindow(hwnd, IID_PPV_ARGS(&dtm));
    if (FAILED(hr) || !dtm) {
        setError(errorOut, QStringLiteral("Failed to obtain DataTransferManager for window."));
        return false;
    }

    removeRegistration(hwnd);

    const std::wstring nativePath = QDir::toNativeSeparators(fi.absoluteFilePath()).toStdWString();
    const std::wstring fileName = fi.fileName().toStdWString();

    auto handler = Callback<DataRequestedHandler>(
        [nativePath, fileName](
            AData::IDataTransferManager*,
            AData::IDataRequestedEventArgs* args) -> HRESULT {
            if (!args) return E_POINTER;
            ComPtr<AData::IDataRequest> req;
            HRESULT reqHr = args->get_Request(&req);
            if (FAILED(reqHr) || !req) return reqHr;

            ComPtr<AData::IDataPackage> pkg;
            reqHr = req->get_Data(&pkg);
            if (FAILED(reqHr) || !pkg) return reqHr;

            ComPtr<AData::IDataPackagePropertySet> props;
            if (SUCCEEDED(pkg->get_Properties(&props)) && props) {
                props->put_Title(HStringReference(fileName.c_str()).Get());
                props->put_Description(HStringReference(nativePath.c_str()).Get());
            }

            ComPtr<AData::IDataRequestDeferral> deferral;
            reqHr = req->GetDeferral(&deferral);
            if (FAILED(reqHr) || !deferral) return reqHr;

            ComPtr<AStor::IStorageFileStatics> fileStatics;
            reqHr = RoGetActivationFactory(
                HStringReference(RuntimeClass_Windows_Storage_StorageFile).Get(),
                IID_PPV_ARGS(&fileStatics));
            if (FAILED(reqHr) || !fileStatics) {
                req->FailWithDisplayText(HStringReference(L"Could not access Windows Storage.").Get());
                deferral->Complete();
                return S_OK;
            }

            ComPtr<StorageFileAsyncOp> asyncOp;
            reqHr = fileStatics->GetFileFromPathAsync(
                HStringReference(nativePath.c_str()).Get(),
                &asyncOp);
            if (FAILED(reqHr) || !asyncOp) {
                req->FailWithDisplayText(HStringReference(L"Could not prepare the file for sharing.").Get());
                deferral->Complete();
                return S_OK;
            }

            auto completed = Callback<StorageFileCompletedHandler>(
                [req, pkg, deferral](StorageFileAsyncOp* op, AFound::AsyncStatus status) -> HRESULT {
                    bool ok = false;
                    if (status == AFound::AsyncStatus::Completed && op) {
                        ComPtr<AStor::IStorageFile> file;
                        if (SUCCEEDED(op->GetResults(&file)) && file) {
                            ComPtr<AStor::IStorageItem> item;
                            if (SUCCEEDED(file.As(&item)) && item) {
                                ComPtr<SingleStorageItemIterable> iterable =
                                    Make<SingleStorageItemIterable>(item);
                                if (iterable &&
                                    SUCCEEDED(pkg->SetStorageItemsReadOnly(iterable.Get()))) {
                                    ok = true;
                                }
                            }
                        }
                    }
                    if (!ok) {
                        req->FailWithDisplayText(
                            HStringReference(L"Could not load the file for sharing.").Get());
                    }
                    deferral->Complete();
                    return S_OK;
                });

            reqHr = asyncOp->put_Completed(completed.Get());
            if (FAILED(reqHr)) {
                req->FailWithDisplayText(HStringReference(L"Could not complete share request.").Get());
                deferral->Complete();
            }
            return S_OK;
        });

    EventRegistrationToken token{};
    hr = dtm->add_DataRequested(handler.Get(), &token);
    if (FAILED(hr)) {
        setError(errorOut, QStringLiteral("Failed to register Windows Share handler."));
        return false;
    }

    shareRegistrations().insert(reinterpret_cast<quintptr>(hwnd), ShareRegistration{dtm, token});

    hr = interop->ShowShareUIForWindow(hwnd);
    if (FAILED(hr)) {
        removeRegistration(hwnd);
        setError(errorOut, QStringLiteral("ShowShareUIForWindow failed (0x%1).")
                               .arg(static_cast<quint32>(hr), 8, 16, QLatin1Char('0')));
        return false;
    }
    return true;
}

#else

bool showWindowsShareUiForFile(
    QWidget*,
    const QString&,
    QString* errorOut) {
    if (errorOut) {
        *errorOut = QStringLiteral("Windows Share is only supported on Windows.");
    }
    return false;
}

#endif
