#define NOMINMAX
#include <windows.h>
#include <shcore.h>
#include <thumbcache.h>
#include <wincodec.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Data.Pdf.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.UI.h>
#include <algorithm>
#include <cmath>
#include <mutex>

namespace {
using namespace winrt;
using namespace Windows::Data::Pdf;
using namespace Windows::Storage::Streams;

// Keep identical to the Inno Setup and MSIX class registrations.
constexpr GUID provider_id{0x7b441eff, 0xf232, 0x4f21,
    {0x9b, 0x1a, 0x78, 0x63, 0x9d, 0x8c, 0x66, 0x46}};

HBITMAP decode_bitmap(const IRandomAccessStream& image, UINT bound) {
    com_ptr<IStream> stream;
    check_hresult(CreateStreamOverRandomAccessStream(get_unknown(image), IID_IStream, stream.put_void()));
    auto factory = create_instance<IWICImagingFactory>(CLSID_WICImagingFactory);
    com_ptr<IWICBitmapDecoder> decoder;
    check_hresult(factory->CreateDecoderFromStream(stream.get(), nullptr,
        WICDecodeMetadataCacheOnDemand, decoder.put()));
    com_ptr<IWICBitmapFrameDecode> frame;
    check_hresult(decoder->GetFrame(0, frame.put()));
    UINT width = 0, height = 0;
    check_hresult(frame->GetSize(&width, &height));
    if (!width || !height || width > 8192 || height > 8192)
        throw_hresult(E_INVALIDARG);
    auto source = frame.as<IWICBitmapSource>();
    const UINT edge = (std::max)(width, height);
    if (edge > bound) {
        // Windows.Data.Pdf takes DIPs. The shell requests a pixel limit.
        width = (std::max)(1u, width * bound / edge);
        height = (std::max)(1u, height * bound / edge);
        com_ptr<IWICBitmapScaler> scaler;
        check_hresult(factory->CreateBitmapScaler(scaler.put()));
        check_hresult(scaler->Initialize(source.get(), width, height, WICBitmapInterpolationModeFant));
        source = scaler.as<IWICBitmapSource>();
    }
    com_ptr<IWICFormatConverter> converter;
    check_hresult(factory->CreateFormatConverter(converter.put()));
    check_hresult(converter->Initialize(source.get(), GUID_WICPixelFormat32bppBGR,
        WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom));
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = static_cast<LONG>(width);
    info.bmiHeader.biHeight = -static_cast<LONG>(height);
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* pixels = nullptr;
    auto bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (!bitmap)
        throw_hresult(E_OUTOFMEMORY);
    auto result = converter->CopyPixels(nullptr, width * 4, width * height * 4,
        static_cast<BYTE*>(pixels));
    if (FAILED(result)) {
        DeleteObject(bitmap);
        throw_hresult(result);
    }
    return bitmap;
}

struct Provider : implements<Provider, IInitializeWithStream, IThumbnailProvider, non_agile> {
    std::mutex mutex;
    com_ptr<IStream> input;

    HRESULT STDMETHODCALLTYPE Initialize(IStream* stream, DWORD) noexcept override {
        if (!stream) return E_INVALIDARG;
        std::lock_guard lock(mutex);
        if (input) return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
        input.copy_from(stream);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetThumbnail(UINT side, HBITMAP* bitmap,
                                           WTS_ALPHATYPE* alpha) noexcept override {
        if (!bitmap || !alpha || !side) return E_INVALIDARG;
        *bitmap = nullptr;
        *alpha = WTSAT_UNKNOWN;
        try {
            std::lock_guard lock(mutex);
            if (!input) return E_UNEXPECTED;
            IRandomAccessStream source{nullptr};
            check_hresult(CreateRandomAccessStreamOverStream(input.get(), BSOS_DEFAULT,
                guid_of<IRandomAccessStream>(), put_abi(source)));
            source.Seek(0);
            auto document = PdfDocument::LoadFromStreamAsync(source).get();
            if (!document.PageCount()) return E_FAIL;
            auto page = document.GetPage(0);
            auto size = page.Size();
            if (!(size.Width > 0 && size.Height > 0 &&
                  std::isfinite(size.Width) && std::isfinite(size.Height))) return E_FAIL;
            const UINT bound = (std::min)(side, 1024u);
            PdfPageRenderOptions options;
            if (size.Width >= size.Height) options.DestinationWidth(bound);
            else options.DestinationHeight(bound);
            options.BackgroundColor({255, 255, 255, 255});
            InMemoryRandomAccessStream image;
            page.RenderToStreamAsync(image, options).get();
            image.Seek(0);
            *bitmap = decode_bitmap(image, bound);
            *alpha = WTSAT_RGB;
            return S_OK;
        } catch (...) {
            return to_hresult();
        }
    }
};

struct Factory : implements<Factory, IClassFactory> {
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID iid, void** object) noexcept override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        try {
            return make_self<Provider>()->QueryInterface(iid, object);
        } catch (...) {
            return to_hresult();
        }
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) noexcept override {
        if (lock) ++get_module_lock(); else --get_module_lock();
        return S_OK;
    }
};
}

STDAPI DllGetClassObject(REFCLSID id, REFIID iid, void** object) {
    if (!object) return E_POINTER;
    *object = nullptr;
    if (id != provider_id) return CLASS_E_CLASSNOTAVAILABLE;
    try {
        return winrt::make_self<Factory>()->QueryInterface(iid, object);
    } catch (...) {
        return winrt::to_hresult();
    }
}

STDAPI DllCanUnloadNow() {
    return winrt::get_module_lock() ? S_FALSE : S_OK;
}
