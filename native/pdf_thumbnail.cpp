#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <shcore.h>
#include <thumbcache.h>
#include <wincodec.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Data.Pdf.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.UI.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace winrt;
using namespace Windows::Data::Pdf;
using namespace Windows::Storage::Streams;

// Keep identical to the Inno Setup and MSIX class registrations.
constexpr GUID provider_id{0x7b441eff, 0xf232, 0x4f21,
    {0x9b, 0x1a, 0x78, 0x63, 0x9d, 0x8c, 0x66, 0x46}};

constexpr size_t kMaxImageBytes = 16u * 1024u * 1024u;
constexpr size_t kMaxOleFileBytes = 64u * 1024u * 1024u;
constexpr size_t kMaxCentralDirBytes = 8u * 1024u * 1024u;
constexpr size_t kMaxXmlBytes = 2u * 1024u * 1024u;
constexpr size_t kMaxZipEntries = 8192u;

uint16_t read_u16_le(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t read_u32_le(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

bool equals_icase(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

bool contains_icase(std::string_view hay, std::string_view needle) noexcept {
    if (needle.empty() || hay.size() < needle.size()) return false;
    for (size_t i = 0; i + needle.size() <= hay.size(); ++i) {
        if (equals_icase(hay.substr(i, needle.size()), needle)) return true;
    }
    return false;
}

bool ends_with_icase(std::string_view s, std::string_view suffix) noexcept {
    return s.size() >= suffix.size() &&
           equals_icase(s.substr(s.size() - suffix.size()), suffix);
}

std::string trim_ascii(std::string_view s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return std::string(s.substr(start, end - start));
}

bool seek_stream(IStream* stream, uint64_t offset) noexcept {
    if (!stream) return false;
    LARGE_INTEGER pos{};
    pos.QuadPart = static_cast<LONGLONG>(offset);
    return SUCCEEDED(stream->Seek(pos, STREAM_SEEK_SET, nullptr));
}

bool stream_size(IStream* stream, uint64_t& outSize) noexcept {
    outSize = 0;
    if (!stream) return false;
    STATSTG st{};
    if (FAILED(stream->Stat(&st, STATFLAG_NONAME))) return false;
    outSize = static_cast<uint64_t>(st.cbSize.QuadPart);
    return true;
}

bool read_exact_stream(IStream* stream, uint8_t* dst, size_t len) noexcept {
    size_t total = 0;
    while (total < len) {
        const ULONG chunk = static_cast<ULONG>((std::min<size_t>)(len - total, 1u << 20));
        ULONG got = 0;
        const HRESULT hr = stream->Read(dst + total, chunk, &got);
        if (FAILED(hr) || got == 0) return false;
        total += got;
    }
    return true;
}

bool read_stream_range(IStream* stream, uint64_t offset, size_t len, std::vector<uint8_t>& out) {
    out.clear();
    if (!seek_stream(stream, offset)) return false;
    out.resize(len);
    if (len == 0) return true;
    if (!read_exact_stream(stream, out.data(), len)) {
        out.clear();
        return false;
    }
    return true;
}

com_ptr<IStream> make_memory_stream(const uint8_t* data, size_t size) {
    if (!data || size == 0 || size > kMaxOleFileBytes) return nullptr;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, size);
    if (!mem) return nullptr;
    void* locked = GlobalLock(mem);
    if (!locked) {
        GlobalFree(mem);
        return nullptr;
    }
    std::memcpy(locked, data, size);
    GlobalUnlock(mem);
    com_ptr<IStream> stream;
    if (FAILED(CreateStreamOnHGlobal(mem, TRUE, stream.put()))) {
        GlobalFree(mem);
        return nullptr;
    }
    return stream;
}

HBITMAP decode_bitmap_from_istream(IStream* stream, UINT bound) {
    if (!stream) throw_hresult(E_INVALIDARG);
    seek_stream(stream, 0);
    auto factory = create_instance<IWICImagingFactory>(CLSID_WICImagingFactory);
    com_ptr<IWICBitmapDecoder> decoder;
    check_hresult(factory->CreateDecoderFromStream(stream, nullptr,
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
        width = (std::max)(1u, static_cast<UINT>(static_cast<uint64_t>(width) * bound / edge));
        height = (std::max)(1u, static_cast<UINT>(static_cast<uint64_t>(height) * bound / edge));
        com_ptr<IWICBitmapScaler> scaler;
        check_hresult(factory->CreateBitmapScaler(scaler.put()));
        check_hresult(scaler->Initialize(source.get(), width, height, WICBitmapInterpolationModeFant));
        source = scaler.as<IWICBitmapSource>();
    }
    com_ptr<IWICFormatConverter> converter;
    check_hresult(factory->CreateFormatConverter(converter.put()));
    check_hresult(converter->Initialize(source.get(), GUID_WICPixelFormat32bppPBGRA,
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
    const UINT stride = width * 4;
    const UINT totalBytes = stride * height;
    auto result = converter->CopyPixels(nullptr, stride, totalBytes, static_cast<BYTE*>(pixels));
    if (FAILED(result)) {
        DeleteObject(bitmap);
        throw_hresult(result);
    }
    // Composite premultiplied BGRA over opaque white so transparent PNGs never turn black in Explorer dark mode.
    auto* bytes = static_cast<BYTE*>(pixels);
    const size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
    for (size_t i = 0; i < pixelCount; ++i) {
        BYTE* px = bytes + i * 4;
        const UINT a = px[3];
        if (a < 255) {
            const UINT inv = 255u - a;
            px[0] = static_cast<BYTE>((std::min)(255u, static_cast<UINT>(px[0]) + inv));
            px[1] = static_cast<BYTE>((std::min)(255u, static_cast<UINT>(px[1]) + inv));
            px[2] = static_cast<BYTE>((std::min)(255u, static_cast<UINT>(px[2]) + inv));
            px[3] = 255;
        }
    }
    return bitmap;
}

HBITMAP decode_bitmap(const IRandomAccessStream& image, UINT bound) {
    com_ptr<IStream> stream;
    check_hresult(CreateStreamOverRandomAccessStream(get_unknown(image), IID_IStream, stream.put_void()));
    return decode_bitmap_from_istream(stream.get(), bound);
}

// ============================================================================
// Self-contained RFC 1951 raw DEFLATE inflater (bounds-checked, no external DLL)
// ============================================================================
struct BitReader {
    const uint8_t* data = nullptr;
    size_t len = 0;
    size_t pos = 0;
    uint64_t buf = 0;
    int bits = 0;

    bool ensure(int n) noexcept {
        while (bits < n) {
            if (pos >= len) return false;
            buf |= static_cast<uint64_t>(data[pos++]) << bits;
            bits += 8;
        }
        return true;
    }

    bool read_bits(int n, uint32_t& out) noexcept {
        if (n == 0) {
            out = 0;
            return true;
        }
        if (!ensure(n)) return false;
        out = static_cast<uint32_t>(buf & ((1ULL << n) - 1ULL));
        buf >>= n;
        bits -= n;
        return true;
    }

    void align_byte() noexcept {
        const int drop = bits & 7;
        buf >>= drop;
        bits -= drop;
    }

    bool read_bytes(uint8_t* dst, size_t n) noexcept {
        align_byte();
        size_t i = 0;
        while (i < n && bits >= 8) {
            dst[i++] = static_cast<uint8_t>(buf & 0xFF);
            buf >>= 8;
            bits -= 8;
        }
        if (i < n) {
            const size_t rem = n - i;
            if (pos + rem > len) return false;
            std::memcpy(dst + i, data + pos, rem);
            pos += rem;
        }
        return true;
    }
};

struct HuffTable {
    static constexpr int kMaxBits = 15;
    std::array<int, kMaxBits + 1> count{};
    std::vector<int> symbols;

    bool build(const int* lengths, int numSymbols) {
        count.fill(0);
        for (int i = 0; i < numSymbols; ++i) {
            const int l = lengths[i];
            if (l < 0 || l > kMaxBits) return false;
            ++count[l];
        }
        if (count[0] == numSymbols) {
            symbols.clear();
            return true;
        }
        int left = 1;
        for (int b = 1; b <= kMaxBits; ++b) {
            left <<= 1;
            left -= count[b];
            if (left < 0) return false;
        }
        std::array<int, kMaxBits + 1> offs{};
        for (int b = 1; b < kMaxBits; ++b) {
            offs[b + 1] = offs[b] + count[b];
        }
        symbols.assign(static_cast<size_t>(numSymbols), 0);
        for (int sym = 0; sym < numSymbols; ++sym) {
            const int l = lengths[sym];
            if (l != 0) {
                symbols[static_cast<size_t>(offs[l]++)] = sym;
            }
        }
        return true;
    }

    bool decode(BitReader& br, int& outSym) const noexcept {
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            uint32_t bit = 0;
            if (!br.read_bits(1, bit)) return false;
            code |= static_cast<int>(bit);
            const int c = count[len];
            if (code - c < first) {
                const int idx = index + (code - first);
                if (idx < 0 || static_cast<size_t>(idx) >= symbols.size()) return false;
                outSym = symbols[static_cast<size_t>(idx)];
                return true;
            }
            index += c;
            first += c;
            first <<= 1;
            code <<= 1;
        }
        return false;
    }
};

bool inflate_codes(BitReader& br, const HuffTable& litlen, const HuffTable& dist,
                   size_t maxOut, std::vector<uint8_t>& out) {
    static constexpr int kLenBase[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static constexpr int kLenExtra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static constexpr int kDistBase[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static constexpr int kDistExtra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };

    while (true) {
        int sym = 0;
        if (!litlen.decode(br, sym)) return false;
        if (sym < 256) {
            if (out.size() >= maxOut) return false;
            out.push_back(static_cast<uint8_t>(sym));
        } else if (sym == 256) {
            return true;
        } else {
            const int li = sym - 257;
            if (li < 0 || li >= 29) return false;
            uint32_t lex = 0;
            if (!br.read_bits(kLenExtra[li], lex)) return false;
            const size_t copyLen = static_cast<size_t>(kLenBase[li] + static_cast<int>(lex));
            int dsym = 0;
            if (!dist.decode(br, dsym) || dsym < 0 || dsym >= 30) return false;
            uint32_t dex = 0;
            if (!br.read_bits(kDistExtra[dsym], dex)) return false;
            const size_t distance = static_cast<size_t>(kDistBase[dsym] + static_cast<int>(dex));
            if (distance == 0 || distance > out.size() || out.size() + copyLen > maxOut) return false;
            for (size_t i = 0; i < copyLen; ++i) {
                const uint8_t b = out[out.size() - distance];
                out.push_back(b);
            }
        }
    }
}

bool inflate_raw(const uint8_t* src, size_t srcLen, size_t maxOut, std::vector<uint8_t>& out) {
    out.clear();
    if (!src) return false;
    BitReader br{src, srcLen};
    uint32_t bfinal = 0;
    do {
        uint32_t btype = 0;
        if (!br.read_bits(1, bfinal) || !br.read_bits(2, btype)) return false;
        if (btype == 0) {
            uint8_t hdr[4]{};
            if (!br.read_bytes(hdr, 4)) return false;
            const uint16_t len = read_u16_le(hdr);
            const uint16_t nlen = read_u16_le(hdr + 2);
            if (static_cast<uint16_t>(len ^ 0xFFFFu) != nlen) return false;
            if (out.size() + len > maxOut) return false;
            const size_t oldSize = out.size();
            out.resize(oldSize + len);
            if (len > 0 && !br.read_bytes(out.data() + oldSize, len)) return false;
        } else if (btype == 1) {
            int litLens[288]{};
            for (int i = 0; i <= 143; ++i) litLens[i] = 8;
            for (int i = 144; i <= 255; ++i) litLens[i] = 9;
            for (int i = 256; i <= 279; ++i) litLens[i] = 7;
            for (int i = 280; i <= 287; ++i) litLens[i] = 8;
            int distLens[32]{};
            for (int i = 0; i < 32; ++i) distLens[i] = 5;
            HuffTable litTbl, distTbl;
            if (!litTbl.build(litLens, 288) || !distTbl.build(distLens, 32)) return false;
            if (!inflate_codes(br, litTbl, distTbl, maxOut, out)) return false;
        } else if (btype == 2) {
            uint32_t hlitRaw = 0, hdistRaw = 0, hclenRaw = 0;
            if (!br.read_bits(5, hlitRaw) || !br.read_bits(5, hdistRaw) || !br.read_bits(4, hclenRaw))
                return false;
            const int nlen = static_cast<int>(hlitRaw) + 257;
            const int ndist = static_cast<int>(hdistRaw) + 1;
            const int ncode = static_cast<int>(hclenRaw) + 4;
            if (nlen > 286 || ndist > 30) return false;
            static constexpr int kOrder[19] = {
                16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
            };
            int codeLens[19]{};
            for (int i = 0; i < ncode; ++i) {
                uint32_t v = 0;
                if (!br.read_bits(3, v)) return false;
                codeLens[kOrder[i]] = static_cast<int>(v);
            }
            HuffTable codeTbl;
            if (!codeTbl.build(codeLens, 19)) return false;
            std::vector<int> lengths(static_cast<size_t>(nlen + ndist), 0);
            int idx = 0;
            while (idx < nlen + ndist) {
                int sym = 0;
                if (!codeTbl.decode(br, sym)) return false;
                if (sym < 16) {
                    lengths[static_cast<size_t>(idx++)] = sym;
                } else {
                    int repLen = 0;
                    int repVal = 0;
                    uint32_t extra = 0;
                    if (sym == 16) {
                        if (idx == 0 || !br.read_bits(2, extra)) return false;
                        repVal = lengths[static_cast<size_t>(idx - 1)];
                        repLen = 3 + static_cast<int>(extra);
                    } else if (sym == 17) {
                        if (!br.read_bits(3, extra)) return false;
                        repLen = 3 + static_cast<int>(extra);
                    } else if (sym == 18) {
                        if (!br.read_bits(7, extra)) return false;
                        repLen = 11 + static_cast<int>(extra);
                    } else {
                        return false;
                    }
                    if (idx + repLen > nlen + ndist) return false;
                    for (int r = 0; r < repLen; ++r) {
                        lengths[static_cast<size_t>(idx++)] = repVal;
                    }
                }
            }
            if (lengths[256] == 0) return false;
            HuffTable litTbl, distTbl;
            if (!litTbl.build(lengths.data(), nlen) ||
                !distTbl.build(lengths.data() + nlen, ndist)) {
                return false;
            }
            if (!inflate_codes(br, litTbl, distTbl, maxOut, out)) return false;
        } else {
            return false;
        }
    } while (!bfinal);
    return true;
}

// ============================================================================
// Streaming ZIP Central Directory reader (reads only needed entries)
// ============================================================================
std::string normalize_zip_path(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (char c : raw) {
        out.push_back(c == '\\' ? '/' : c);
    }
    while (!out.empty() && out.front() == '/') out.erase(out.begin());
    while (out.size() >= 2 && out[0] == '.' && out[1] == '/') out.erase(0, 2);
    return out;
}

struct ZipEntry {
    std::string name;
    uint16_t method = 0;
    uint32_t compSize = 0;
    uint32_t uncompSize = 0;
    uint32_t localHeaderOffset = 0;
};

class ZipReader {
public:
    bool open(IStream* stream) {
        stream_ = stream;
        entries_.clear();
        if (!stream_ || !stream_size(stream_, fileSize_) || fileSize_ < 22) return false;
        const size_t tailLen = static_cast<size_t>((std::min<uint64_t>)(fileSize_, 65557ULL));
        std::vector<uint8_t> tail;
        if (!read_stream_range(stream_, fileSize_ - tailLen, tailLen, tail)) return false;
        int eocdPos = -1;
        for (int i = static_cast<int>(tail.size()) - 22; i >= 0; --i) {
            if (read_u32_le(tail.data() + i) == 0x06054b50u) {
                eocdPos = i;
                break;
            }
        }
        if (eocdPos < 0) return false;
        const uint8_t* eocd = tail.data() + eocdPos;
        const uint32_t cdSize = read_u32_le(eocd + 12);
        const uint32_t cdOffset = read_u32_le(eocd + 16);
        if (cdSize > kMaxCentralDirBytes || static_cast<uint64_t>(cdOffset) + cdSize > fileSize_) {
            return false;
        }
        std::vector<uint8_t> cd;
        if (!read_stream_range(stream_, cdOffset, cdSize, cd)) return false;
        size_t pos = 0;
        while (pos + 46 <= cd.size() && entries_.size() < kMaxZipEntries) {
            if (read_u32_le(cd.data() + pos) != 0x02014b50u) break;
            const uint16_t method = read_u16_le(cd.data() + pos + 10);
            const uint32_t compSize = read_u32_le(cd.data() + pos + 20);
            const uint32_t uncompSize = read_u32_le(cd.data() + pos + 24);
            const uint16_t nameLen = read_u16_le(cd.data() + pos + 28);
            const uint16_t extraLen = read_u16_le(cd.data() + pos + 30);
            const uint16_t commentLen = read_u16_le(cd.data() + pos + 32);
            const uint32_t localOff = read_u32_le(cd.data() + pos + 42);
            const size_t next = pos + 46 + nameLen + extraLen + commentLen;
            if (next > cd.size()) break;
            ZipEntry e;
            e.name = normalize_zip_path(std::string_view(
                reinterpret_cast<const char*>(cd.data() + pos + 46), nameLen));
            e.method = method;
            e.compSize = compSize;
            e.uncompSize = uncompSize;
            e.localHeaderOffset = localOff;
            if (!e.name.empty() && e.name.back() != '/') {
                entries_.push_back(std::move(e));
            }
            pos = next;
        }
        return !entries_.empty();
    }

    const ZipEntry* find(std::string_view name) const noexcept {
        const std::string target = normalize_zip_path(name);
        if (target.empty()) return nullptr;
        for (const auto& e : entries_) {
            if (e.name == target) return &e;
        }
        for (const auto& e : entries_) {
            if (equals_icase(e.name, target)) return &e;
        }
        return nullptr;
    }

    const std::vector<ZipEntry>& entries() const noexcept { return entries_; }

    bool extract(const ZipEntry& e, size_t maxBytes, std::vector<uint8_t>& out) const {
        out.clear();
        if (!stream_ || e.compSize == 0 || e.compSize > maxBytes || e.uncompSize > maxBytes) {
            return false;
        }
        if (static_cast<uint64_t>(e.localHeaderOffset) + 30 > fileSize_) return false;
        std::vector<uint8_t> lh;
        if (!read_stream_range(stream_, e.localHeaderOffset, 30, lh)) return false;
        if (read_u32_le(lh.data()) != 0x04034b50u) return false;
        const uint16_t nameLen = read_u16_le(lh.data() + 26);
        const uint16_t extraLen = read_u16_le(lh.data() + 28);
        const uint64_t dataOff = static_cast<uint64_t>(e.localHeaderOffset) + 30 + nameLen + extraLen;
        if (dataOff + e.compSize > fileSize_) return false;
        std::vector<uint8_t> comp;
        if (!read_stream_range(stream_, dataOff, e.compSize, comp)) return false;
        if (e.method == 0) {
            out = std::move(comp);
            return !out.empty();
        }
        if (e.method == 8) {
            if (!inflate_raw(comp.data(), comp.size(), maxBytes, out)) {
                out.clear();
                return false;
            }
            return !out.empty();
        }
        return false;
    }

    bool read_entry(std::string_view name, size_t maxBytes, std::vector<uint8_t>& out) const {
        const ZipEntry* e = find(name);
        return e ? extract(*e, maxBytes, out) : false;
    }

private:
    IStream* stream_ = nullptr;
    uint64_t fileSize_ = 0;
    std::vector<ZipEntry> entries_;
};

// ============================================================================
// Minimal XML helpers for EPUB container.xml / OPF / cover XHTML parsing
// ============================================================================
std::string xml_decode_entities(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '&') {
            const size_t semi = s.find(';', i + 1);
            if (semi != std::string_view::npos && semi - i <= 10) {
                const std::string_view ent = s.substr(i + 1, semi - i - 1);
                if (ent == "amp") { out.push_back('&'); i = semi; continue; }
                if (ent == "lt") { out.push_back('<'); i = semi; continue; }
                if (ent == "gt") { out.push_back('>'); i = semi; continue; }
                if (ent == "quot") { out.push_back('"'); i = semi; continue; }
                if (ent == "apos") { out.push_back('\''); i = semi; continue; }
                if (!ent.empty() && ent[0] == '#') {
                    uint32_t cp = 0;
                    bool ok = false;
                    if (ent.size() > 2 && (ent[1] == 'x' || ent[1] == 'X')) {
                        ok = true;
                        for (size_t k = 2; k < ent.size(); ++k) {
                            const char c = ent[k];
                            cp <<= 4;
                            if (c >= '0' && c <= '9') cp |= static_cast<uint32_t>(c - '0');
                            else if (c >= 'a' && c <= 'f') cp |= static_cast<uint32_t>(c - 'a' + 10);
                            else if (c >= 'A' && c <= 'F') cp |= static_cast<uint32_t>(c - 'A' + 10);
                            else { ok = false; break; }
                        }
                    } else if (ent.size() > 1) {
                        ok = true;
                        for (size_t k = 1; k < ent.size(); ++k) {
                            const char c = ent[k];
                            if (c >= '0' && c <= '9') cp = cp * 10u + static_cast<uint32_t>(c - '0');
                            else { ok = false; break; }
                        }
                    }
                    if (ok && cp > 0 && cp < 128) {
                        out.push_back(static_cast<char>(cp));
                        i = semi;
                        continue;
                    }
                }
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

std::string percent_decode(std::string_view s) {
    auto hex_val = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            const int hi = hex_val(s[i + 1]);
            const int lo = hex_val(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

std::string zip_parent_dir(std::string_view path) {
    const std::string p = normalize_zip_path(path);
    const size_t slash = p.rfind('/');
    return slash == std::string::npos ? std::string{} : p.substr(0, slash);
}

std::string zip_basename_lower(std::string_view path) {
    const std::string p = normalize_zip_path(path);
    const size_t slash = p.rfind('/');
    return to_lower_ascii(slash == std::string::npos ? std::string_view(p) : std::string_view(p).substr(slash + 1));
}

std::string resolve_zip_href(std::string_view baseDir, std::string_view rawHref) {
    std::string href = trim_ascii(xml_decode_entities(rawHref));
    const size_t hash = href.find('#');
    if (hash != std::string::npos) href.resize(hash);
    const size_t q = href.find('?');
    if (q != std::string::npos) href.resize(q);
    if (href.empty()) return {};
    href = percent_decode(href);
    for (char& c : href) {
        if (c == '\\') c = '/';
    }
    std::string combined = (!href.empty() && href.front() == '/') || baseDir.empty()
                               ? href
                               : (std::string(baseDir) + "/" + href);
    std::vector<std::string> stack;
    size_t pos = 0;
    while (pos < combined.size()) {
        const size_t slash = combined.find('/', pos);
        const size_t end = (slash == std::string::npos) ? combined.size() : slash;
        const std::string_view seg(combined.data() + pos, end - pos);
        if (!seg.empty() && seg != ".") {
            if (seg == "..") {
                if (stack.empty()) return {};
                stack.pop_back();
            } else {
                stack.emplace_back(seg);
            }
        }
        if (slash == std::string::npos) break;
        pos = slash + 1;
    }
    std::string out;
    for (size_t i = 0; i < stack.size(); ++i) {
        if (i > 0) out.push_back('/');
        out += stack[i];
    }
    return out;
}

bool is_raster_image(std::string_view mediaType, std::string_view path) {
    const std::string mt = to_lower_ascii(trim_ascii(mediaType));
    if (mt.find("svg") != std::string::npos) return false;
    if (mt == "image/jpeg" || mt == "image/jpg" || mt == "image/png" ||
        mt == "image/webp" || mt == "image/gif" || mt == "image/bmp") {
        return true;
    }
    if (!mt.empty()) return false;
    return ends_with_icase(path, ".jpg") || ends_with_icase(path, ".jpeg") ||
           ends_with_icase(path, ".png") || ends_with_icase(path, ".webp") ||
           ends_with_icase(path, ".gif") || ends_with_icase(path, ".bmp");
}

bool is_html_item(std::string_view mediaType, std::string_view path) {
    const std::string mt = to_lower_ascii(trim_ascii(mediaType));
    if (mt == "application/xhtml+xml" || mt == "text/html") return true;
    return ends_with_icase(path, ".xhtml") || ends_with_icase(path, ".html") ||
           ends_with_icase(path, ".htm");
}

bool has_token_icase(std::string_view list, std::string_view token) {
    size_t i = 0;
    while (i < list.size()) {
        while (i < list.size() && std::isspace(static_cast<unsigned char>(list[i]))) ++i;
        const size_t start = i;
        while (i < list.size() && !std::isspace(static_cast<unsigned char>(list[i]))) ++i;
        if (i > start && equals_icase(list.substr(start, i - start), token)) return true;
    }
    return false;
}

std::string xml_local_name(std::string_view name) {
    const size_t colon = name.rfind(':');
    return std::string(colon == std::string_view::npos ? name : name.substr(colon + 1));
}

std::string xml_attr_value(std::string_view tagBody, std::string_view wantedLocalName) {
    size_t i = 0;
    while (i < tagBody.size()) {
        while (i < tagBody.size() && std::isspace(static_cast<unsigned char>(tagBody[i]))) ++i;
        if (i >= tagBody.size() || tagBody[i] == '/') break;
        const size_t nameStart = i;
        while (i < tagBody.size() && !std::isspace(static_cast<unsigned char>(tagBody[i])) &&
               tagBody[i] != '=' && tagBody[i] != '/') {
            ++i;
        }
        const std::string attrName(tagBody.substr(nameStart, i - nameStart));
        while (i < tagBody.size() && std::isspace(static_cast<unsigned char>(tagBody[i]))) ++i;
        if (i >= tagBody.size() || tagBody[i] != '=') continue;
        ++i;
        while (i < tagBody.size() && std::isspace(static_cast<unsigned char>(tagBody[i]))) ++i;
        if (i >= tagBody.size() || (tagBody[i] != '"' && tagBody[i] != '\'')) continue;
        const char quote = tagBody[i++];
        const size_t valStart = i;
        while (i < tagBody.size() && tagBody[i] != quote) ++i;
        const std::string_view rawVal = tagBody.substr(valStart, i - valStart);
        if (i < tagBody.size()) ++i;
        if (equals_icase(xml_local_name(attrName), wantedLocalName)) {
            return xml_decode_entities(rawVal);
        }
    }
    return {};
}

template <typename Callback>
void scan_xml_start_tags(std::string_view xml, Callback&& cb) {
    size_t pos = 0;
    while (pos < xml.size()) {
        const size_t lt = xml.find('<', pos);
        if (lt == std::string_view::npos) break;
        if (xml.substr(lt, 4) == "<!--") {
            const size_t endComment = xml.find("-->", lt + 4);
            if (endComment == std::string_view::npos) break;
            pos = endComment + 3;
            continue;
        }
        if (lt + 1 >= xml.size()) break;
        const char next = xml[lt + 1];
        if (next == '?' || next == '!' || next == '/') {
            const size_t gt = xml.find('>', lt + 2);
            if (gt == std::string_view::npos) break;
            pos = gt + 1;
            continue;
        }
        size_t i = lt + 1;
        char inQuote = 0;
        while (i < xml.size()) {
            const char c = xml[i];
            if (inQuote) {
                if (c == inQuote) inQuote = 0;
            } else {
                if (c == '"' || c == '\'') inQuote = c;
                else if (c == '>') break;
            }
            ++i;
        }
        if (i >= xml.size()) break;
        const std::string_view content = xml.substr(lt + 1, i - lt - 1);
        size_t nameEnd = 0;
        while (nameEnd < content.size() && !std::isspace(static_cast<unsigned char>(content[nameEnd])) &&
               content[nameEnd] != '/') {
            ++nameEnd;
        }
        const std::string localName = xml_local_name(content.substr(0, nameEnd));
        const std::string_view attrs = content.substr(nameEnd);
        if (!cb(localName, attrs)) return;
        pos = i + 1;
    }
}

std::string find_cover_image_in_xhtml(std::string_view xhtml, std::string_view xhtmlDir) {
    std::string found;
    scan_xml_start_tags(xhtml, [&](const std::string& tag, std::string_view attrs) {
        if (equals_icase(tag, "img")) {
            const std::string src = xml_attr_value(attrs, "src");
            const std::string resolved = resolve_zip_href(xhtmlDir, src);
            if (!resolved.empty() && is_raster_image({}, resolved)) {
                found = resolved;
                return false;
            }
        } else if (equals_icase(tag, "image")) {
            const std::string href = xml_attr_value(attrs, "href");
            const std::string resolved = resolve_zip_href(xhtmlDir, href);
            if (!resolved.empty() && is_raster_image({}, resolved)) {
                found = resolved;
                return false;
            }
        }
        return true;
    });
    return found;
}

// ============================================================================
// Format-specific thumbnail extraction
// ============================================================================
bool try_decode_bytes(const std::vector<uint8_t>& bytes, UINT bound, HBITMAP* bitmap) {
    if (bytes.empty()) return false;
    auto mem = make_memory_stream(bytes.data(), bytes.size());
    if (!mem) return false;
    *bitmap = decode_bitmap_from_istream(mem.get(), bound);
    return *bitmap != nullptr;
}

bool try_eps_tiff_thumbnail(IStream* input, uint64_t totalSize, UINT bound, HBITMAP* bitmap) {
    if (totalSize < 30) return false;
    std::vector<uint8_t> hdr;
    if (!read_stream_range(input, 0, 30, hdr)) return false;
    const uint32_t tiffOff = read_u32_le(hdr.data() + 20);
    const uint32_t tiffLen = read_u32_le(hdr.data() + 24);
    if (tiffOff < 30 || tiffLen == 0 || tiffLen > kMaxImageBytes ||
        static_cast<uint64_t>(tiffOff) + tiffLen > totalSize) {
        return false;
    }
    std::vector<uint8_t> tiff;
    if (!read_stream_range(input, tiffOff, tiffLen, tiff)) return false;
    return try_decode_bytes(tiff, bound, bitmap);
}

bool try_hwp_ole_thumbnail(IStream* input, uint64_t totalSize, UINT bound, HBITMAP* bitmap) {
    if (totalSize == 0 || totalSize > kMaxOleFileBytes) return false;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, static_cast<SIZE_T>(totalSize));
    if (!mem) return false;
    void* locked = GlobalLock(mem);
    if (!locked) {
        GlobalFree(mem);
        return false;
    }
    const bool okRead = seek_stream(input, 0) &&
                        read_exact_stream(input, static_cast<uint8_t*>(locked), static_cast<size_t>(totalSize));
    GlobalUnlock(mem);
    if (!okRead) {
        GlobalFree(mem);
        return false;
    }
    com_ptr<ILockBytes> lockBytes;
    if (FAILED(CreateILockBytesOnHGlobal(mem, TRUE, lockBytes.put()))) {
        GlobalFree(mem);
        return false;
    }
    com_ptr<IStorage> storage;
    if (FAILED(StgOpenStorageOnILockBytes(lockBytes.get(), nullptr,
            STGM_READ | STGM_SHARE_EXCLUSIVE, nullptr, 0, storage.put()))) {
        return false;
    }
    com_ptr<IStream> prvStream;
    if (FAILED(storage->OpenStream(L"PrvImage", nullptr,
            STGM_READ | STGM_SHARE_EXCLUSIVE, 0, prvStream.put()))) {
        return false;
    }
    uint64_t prvSize = 0;
    if (!stream_size(prvStream.get(), prvSize) || prvSize == 0 || prvSize > kMaxImageBytes) {
        return false;
    }
    *bitmap = decode_bitmap_from_istream(prvStream.get(), bound);
    return *bitmap != nullptr;
}

bool try_zip_thumbnail(IStream* input, UINT bound, HBITMAP* bitmap) {
    ZipReader zip;
    if (!zip.open(input)) return false;

    // 1. HWPX embedded preview image
    for (const char* candidate : {
             "Preview/PrvImage.png",
             "Preview/PrvImage.gif",
             "Preview/PrvImage.bmp",
             "Preview/PrvImage.jpg",
             "Preview/PrvImage.jpeg",
         }) {
        std::vector<uint8_t> img;
        if (zip.read_entry(candidate, kMaxImageBytes, img)) {
            try {
                if (try_decode_bytes(img, bound, bitmap)) return true;
            } catch (...) {}
        }
    }

    // 2. EPUB 2/3 cover image (5-tier selection matching PdfBridge::extractEmbeddedPreview)
    std::vector<uint8_t> containerBytes;
    if (!zip.read_entry("META-INF/container.xml", kMaxXmlBytes, containerBytes)) {
        return false;
    }
    std::string opfPath;
    const std::string_view containerXml(
        reinterpret_cast<const char*>(containerBytes.data()), containerBytes.size());
    scan_xml_start_tags(containerXml, [&](const std::string& tag, std::string_view attrs) {
        if (equals_icase(tag, "rootfile")) {
            const std::string fp = xml_attr_value(attrs, "full-path");
            if (!fp.empty()) {
                opfPath = resolve_zip_href({}, fp);
                return false;
            }
        }
        return true;
    });

    std::vector<std::string> candidates;
    auto push_unique = [&candidates](const std::string& path) {
        if (path.empty()) return;
        for (const auto& existing : candidates) {
            if (equals_icase(existing, path)) return;
        }
        candidates.push_back(path);
    };

    if (!opfPath.empty()) {
        std::vector<uint8_t> opfBytes;
        if (zip.read_entry(opfPath, kMaxXmlBytes, opfBytes)) {
            const std::string opfDir = zip_parent_dir(opfPath);
            struct ManifestItem {
                std::string id;
                std::string path;
                std::string mediaType;
                std::string properties;
            };
            std::string coverId;
            std::vector<ManifestItem> items;
            const std::string_view opfXml(
                reinterpret_cast<const char*>(opfBytes.data()), opfBytes.size());
            scan_xml_start_tags(opfXml, [&](const std::string& tag, std::string_view attrs) {
                if (equals_icase(tag, "meta")) {
                    if (coverId.empty() && equals_icase(xml_attr_value(attrs, "name"), "cover")) {
                        coverId = trim_ascii(xml_attr_value(attrs, "content"));
                    }
                } else if (equals_icase(tag, "item")) {
                    ManifestItem it;
                    it.id = trim_ascii(xml_attr_value(attrs, "id"));
                    it.path = resolve_zip_href(opfDir, xml_attr_value(attrs, "href"));
                    it.mediaType = trim_ascii(xml_attr_value(attrs, "media-type"));
                    it.properties = xml_attr_value(attrs, "properties");
                    if (!it.path.empty()) items.push_back(std::move(it));
                }
                return true;
            });

            // (1) EPUB 3 properties="cover-image"
            for (const auto& it : items) {
                if (has_token_icase(it.properties, "cover-image") &&
                    is_raster_image(it.mediaType, it.path)) {
                    push_unique(it.path);
                }
            }
            // (2) EPUB 2 <meta name="cover"> pointing directly to raster image
            if (!coverId.empty()) {
                for (const auto& it : items) {
                    if (it.id == coverId && is_raster_image(it.mediaType, it.path)) {
                        push_unique(it.path);
                    }
                }
                // (3) EPUB 2 <meta name="cover"> pointing to XHTML wrapper
                for (const auto& it : items) {
                    if (it.id == coverId && is_html_item(it.mediaType, it.path)) {
                        std::vector<uint8_t> xhtmlBytes;
                        if (zip.read_entry(it.path, kMaxXmlBytes, xhtmlBytes)) {
                            const std::string_view xhtml(
                                reinterpret_cast<const char*>(xhtmlBytes.data()), xhtmlBytes.size());
                            push_unique(find_cover_image_in_xhtml(xhtml, zip_parent_dir(it.path)));
                        }
                    }
                }
            }
            // (4) Manifest raster image whose id or basename contains "cover"
            for (const auto& it : items) {
                if (is_raster_image(it.mediaType, it.path) &&
                    (contains_icase(it.id, "cover") ||
                     contains_icase(zip_basename_lower(it.path), "cover"))) {
                    push_unique(it.path);
                }
            }
        }
    }

    // (5) Fallback ZIP scan for any raster image containing "cover" in basename
    if (candidates.empty()) {
        for (const auto& e : zip.entries()) {
            if (is_raster_image({}, e.name) && contains_icase(zip_basename_lower(e.name), "cover")) {
                push_unique(e.name);
            }
        }
    }

    for (const auto& cand : candidates) {
        std::vector<uint8_t> imgBytes;
        if (zip.read_entry(cand, kMaxImageBytes, imgBytes)) {
            try {
                if (try_decode_bytes(imgBytes, bound, bitmap)) return true;
            } catch (...) {}
        }
    }
    return false;
}

bool try_pdf_thumbnail(IStream* input, UINT bound, HBITMAP* bitmap) {
    seek_stream(input, 0);
    IRandomAccessStream source{nullptr};
    check_hresult(CreateRandomAccessStreamOverStream(input, BSOS_DEFAULT,
        guid_of<IRandomAccessStream>(), put_abi(source)));
    source.Seek(0);
    auto document = PdfDocument::LoadFromStreamAsync(source).get();
    if (!document.PageCount()) return false;
    auto page = document.GetPage(0);
    auto size = page.Size();
    if (!(size.Width > 0 && size.Height > 0 &&
          std::isfinite(size.Width) && std::isfinite(size.Height))) {
        return false;
    }
    PdfPageRenderOptions options;
    if (size.Width >= size.Height) options.DestinationWidth(bound);
    else options.DestinationHeight(bound);
    options.BackgroundColor({255, 255, 255, 255});
    InMemoryRandomAccessStream image;
    page.RenderToStreamAsync(image, options).get();
    image.Seek(0);
    *bitmap = decode_bitmap(image, bound);
    return *bitmap != nullptr;
}

bool has_pdf_header(const uint8_t* data, size_t len) noexcept {
    constexpr uint8_t kSig[5] = {'%', 'P', 'D', 'F', '-'};
    if (len < 5) return false;
    for (size_t i = 0; i + 5 <= len; ++i) {
        if (std::memcmp(data + i, kSig, 5) == 0) return true;
    }
    return false;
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
            const UINT bound = (std::min)(side, 1024u);
            uint64_t totalSize = 0;
            if (!stream_size(input.get(), totalSize) || totalSize == 0) return E_FAIL;

            const size_t sniffLen = static_cast<size_t>((std::min<uint64_t>)(totalSize, 1024ULL));
            std::vector<uint8_t> head;
            if (!read_stream_range(input.get(), 0, sniffLen, head)) return E_FAIL;

            constexpr uint8_t kEpsMagic[4] = {0xC5, 0xD0, 0xD3, 0xC6};
            constexpr uint8_t kOleMagic[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
            constexpr uint8_t kZipLocal[4] = {0x50, 0x4B, 0x03, 0x04};
            constexpr uint8_t kZipEmpty[4] = {0x50, 0x4B, 0x05, 0x06};

            bool ok = false;
            if (has_pdf_header(head.data(), head.size())) {
                ok = try_pdf_thumbnail(input.get(), bound, bitmap);
            } else if (head.size() >= 30 && std::memcmp(head.data(), kEpsMagic, 4) == 0) {
                ok = try_eps_tiff_thumbnail(input.get(), totalSize, bound, bitmap);
            } else if (head.size() >= 8 && std::memcmp(head.data(), kOleMagic, 8) == 0) {
                ok = try_hwp_ole_thumbnail(input.get(), totalSize, bound, bitmap);
            } else if (head.size() >= 4 &&
                       (std::memcmp(head.data(), kZipLocal, 4) == 0 ||
                        std::memcmp(head.data(), kZipEmpty, 4) == 0)) {
                ok = try_zip_thumbnail(input.get(), bound, bitmap);
            } else {
                ok = try_pdf_thumbnail(input.get(), bound, bitmap);
            }

            if (!ok || !*bitmap) {
                if (*bitmap) {
                    DeleteObject(*bitmap);
                    *bitmap = nullptr;
                }
                return E_FAIL;
            }
            *alpha = WTSAT_RGB;
            return S_OK;
        } catch (...) {
            if (*bitmap) {
                DeleteObject(*bitmap);
                *bitmap = nullptr;
            }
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
