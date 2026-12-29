#include "ocr_onnx_engine.h"
#include "../i18n.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStringList>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#pragma warning(push)
#pragma warning(disable: 4100 4127 4201 4458)
#include "third_party/onnxruntime_c_api.h"
#pragma warning(pop)

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace leaflet::ocr {

namespace {

[[noreturn]] void fail(const QString& msg) {
    throw std::runtime_error(msg.toUtf8().constData());
}

void checkOrt(const OrtApi* api, OrtStatus* status, const char* context) {
    if (!status) return;
    const char* raw = api->GetErrorMessage(status);
    const QString msg = QStringLiteral("%1: %2").arg(QString::fromUtf8(context), QString::fromUtf8(raw ? raw : "unknown error"));
    api->ReleaseStatus(status);
    fail(msg);
}

QString findOrtDll() {
    const QString appDir = QCoreApplication::applicationDirPath();
    QStringList dirs = {
        appDir,
        appDir + QStringLiteral("/ocr"),
        appDir + QStringLiteral("/_internal/onnxruntime/capi"),
        QDir(appDir).filePath(QStringLiteral("../_internal/onnxruntime/capi")),
    };
    const QString envDir = qEnvironmentVariable("LEAFLET_ORT_DIR");
    if (!envDir.isEmpty()) dirs.prepend(envDir);

    for (const QString& d : dirs) {
        const QString p = QDir(d).filePath(QStringLiteral("onnxruntime.dll"));
        if (QFile::exists(p)) return p;
    }
    return QStringLiteral("onnxruntime.dll");
}

QString findModelFile(const QString& filename) {
    const QString appDir = QCoreApplication::applicationDirPath();
    QStringList dirs = {
        appDir + QStringLiteral("/models"),
        appDir + QStringLiteral("/_internal/rapidocr/models"),
        QDir(appDir).filePath(QStringLiteral("../_internal/rapidocr/models")),
        appDir + QStringLiteral("/ocr/models"),
    };
    const QString envDir = qEnvironmentVariable("RAPIDOCR_MODEL_DIR");
    if (!envDir.isEmpty()) dirs.prepend(envDir);
    const QString localApp = qEnvironmentVariable("LOCALAPPDATA");
    if (!localApp.isEmpty()) dirs.append(QDir(localApp).filePath(QStringLiteral("sPDF/models")));

    for (const QString& d : dirs) {
        const QString p = QDir(d).filePath(filename);
        if (QFile::exists(p)) return p;
    }
    fail(QStringLiteral("Missing offline OCR model: %1").arg(filename));
}

struct OrtSessionHandle {
    const OrtApi* api = nullptr;
    OrtSession* ptr = nullptr;
    std::string inputName;
    std::string outputName;

    void reset() noexcept {
        if (api && ptr) {
            api->ReleaseSession(ptr);
            ptr = nullptr;
        }
    }

    ~OrtSessionHandle() {
        reset();
    }

    void load(OrtEnv* env, OrtSessionOptions* opts, OrtAllocator* alloc, const QString& modelPath) {
        const std::wstring wPath = QDir::toNativeSeparators(modelPath).toStdWString();
        checkOrt(api, api->CreateSession(env, wPath.c_str(), opts, &ptr), "CreateSession");
        char* inRaw = nullptr;
        checkOrt(api, api->SessionGetInputName(ptr, 0, alloc, &inRaw), "SessionGetInputName");
        inputName = inRaw ? inRaw : "";
        if (inRaw) api->AllocatorFree(alloc, inRaw);

        char* outRaw = nullptr;
        checkOrt(api, api->SessionGetOutputName(ptr, 0, alloc, &outRaw), "SessionGetOutputName");
        outputName = outRaw ? outRaw : "";
        if (outRaw) api->AllocatorFree(alloc, outRaw);
    }
};

void packNormalizedImageCHW(const RgbImage& img, float* dst, int dstStrideW, int dstH, int resizedW) {
    const int plane = dstH * dstStrideW;
    for (int y = 0; y < dstH; ++y) {
        const uint8_t* row = img.data.data() + static_cast<size_t>(y) * img.w * 3;
        for (int x = 0; x < resizedW; ++x) {
            const size_t idx = static_cast<size_t>(y) * dstStrideW + x;
            dst[idx] = (static_cast<float>(row[x * 3 + 0]) / 255.0f - 0.5f) / 0.5f;
            dst[plane + idx] = (static_cast<float>(row[x * 3 + 1]) / 255.0f - 0.5f) / 0.5f;
            dst[plane * 2 + idx] = (static_cast<float>(row[x * 3 + 2]) / 255.0f - 0.5f) / 0.5f;
        }
    }
}

} // namespace

struct OnnxOcrEngine::Impl {
    HMODULE dll = nullptr;
    const OrtApi* api = nullptr;
    OrtEnv* env = nullptr;
    OrtSessionOptions* opts = nullptr;
    OrtAllocator* alloc = nullptr;
    OrtMemoryInfo* memInfo = nullptr;

    OrtSessionHandle det;
    OrtSessionHandle cls;
    OrtSessionHandle rec;
    std::vector<QString> charset;

    ~Impl() {
        rec.reset();
        cls.reset();
        det.reset();
        if (api) {
            if (memInfo) api->ReleaseMemoryInfo(memInfo);
            if (opts) api->ReleaseSessionOptions(opts);
            if (env) api->ReleaseEnv(env);
        }
        if (dll) FreeLibrary(dll);
    }

    std::vector<Quad> runDet(const RgbImage& img) {
        const int h = img.h;
        const int w = img.w;
        float ratio = 1.0f;
        if (std::min(h, w) < 736) {
            ratio = 736.0f / static_cast<float>(std::min(h, w));
        }
        const int rh = std::max(32, static_cast<int>(std::lround((h * ratio) / 32.0f)) * 32);
        const int rw = std::max(32, static_cast<int>(std::lround((w * ratio) / 32.0f)) * 32);
        const RgbImage resized = resizeBilinear(img, rw, rh);

        std::vector<float> inputData(static_cast<size_t>(3) * rh * rw, 0.0f);
        packNormalizedImageCHW(resized, inputData.data(), rw, rh, rw);

        const int64_t dims[4] = {1, 3, rh, rw};
        OrtValue* inTensor = nullptr;
        checkOrt(api, api->CreateTensorWithDataAsOrtValue(
            memInfo, inputData.data(), inputData.size() * sizeof(float),
            dims, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &inTensor), "Det input tensor");

        const char* inNames[1] = {det.inputName.c_str()};
        const char* outNames[1] = {det.outputName.c_str()};
        OrtValue* outTensor = nullptr;
        const OrtStatus* st = api->Run(det.ptr, nullptr, inNames, &inTensor, 1, outNames, 1, &outTensor);
        api->ReleaseValue(inTensor);
        checkOrt(api, const_cast<OrtStatus*>(st), "Det Run");

        OrtTensorTypeAndShapeInfo* info = nullptr;
        checkOrt(api, api->GetTensorTypeAndShape(outTensor, &info), "Det GetTensorTypeAndShape");
        std::vector<int64_t> outShape(4, 1);
        checkOrt(api, api->GetDimensions(info, outShape.data(), outShape.size()), "Det GetDimensions");
        api->ReleaseTensorTypeAndShapeInfo(info);

        float* outData = nullptr;
        checkOrt(api, api->GetTensorMutableData(outTensor, reinterpret_cast<void**>(&outData)), "Det GetData");
        const int outH = static_cast<int>(outShape[2]);
        const int outW = static_cast<int>(outShape[3]);
        const auto boxes = dbPostProcess(outData, outW, outH, w, h, 0.3f, 0.5f, 1.6f, 1000, true);
        api->ReleaseValue(outTensor);
        return boxes;
    }

    void runCls(std::vector<RgbImage>& crops) {
        constexpr int kBatch = 6;
        constexpr int kH = 48;
        constexpr int kW = 192;
        const int n = static_cast<int>(crops.size());
        if (n == 0) return;

        std::vector<int> order(static_cast<size_t>(n));
        std::iota(order.begin(), order.end(), 0);
        std::sort(order.begin(), order.end(), [&](int a, int b) {
            const float ra = static_cast<float>(crops[a].w) / std::max(1, crops[a].h);
            const float rb = static_cast<float>(crops[b].w) / std::max(1, crops[b].h);
            return ra < rb;
        });

        for (int beg = 0; beg < n; beg += kBatch) {
            const int end = std::min(n, beg + kBatch);
            const int bs = end - beg;
            std::vector<float> batch(static_cast<size_t>(bs) * 3 * kH * kW, 0.0f);
            for (int i = 0; i < bs; ++i) {
                const auto& c = crops[order[static_cast<size_t>(beg + i)]];
                const float ratio = static_cast<float>(c.w) / std::max(1, c.h);
                const int rw = std::min(kW, std::max(1, static_cast<int>(std::ceil(kH * ratio))));
                const RgbImage resized = resizeBilinear(c, rw, kH);
                packNormalizedImageCHW(resized, batch.data() + static_cast<size_t>(i) * 3 * kH * kW, kW, kH, rw);
            }

            const int64_t dims[4] = {bs, 3, kH, kW};
            OrtValue* inTensor = nullptr;
            checkOrt(api, api->CreateTensorWithDataAsOrtValue(
                memInfo, batch.data(), batch.size() * sizeof(float),
                dims, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &inTensor), "Cls input tensor");
            const char* inNames[1] = {cls.inputName.c_str()};
            const char* outNames[1] = {cls.outputName.c_str()};
            OrtValue* outTensor = nullptr;
            const OrtStatus* st = api->Run(cls.ptr, nullptr, inNames, &inTensor, 1, outNames, 1, &outTensor);
            api->ReleaseValue(inTensor);
            checkOrt(api, const_cast<OrtStatus*>(st), "Cls Run");

            float* outData = nullptr;
            checkOrt(api, api->GetTensorMutableData(outTensor, reinterpret_cast<void**>(&outData)), "Cls GetData");
            for (int i = 0; i < bs; ++i) {
                const float p0 = outData[i * 2 + 0];
                const float p1 = outData[i * 2 + 1];
                if (p1 > p0 && p1 > 0.9f) {
                    const int idx = order[static_cast<size_t>(beg + i)];
                    crops[idx] = rotate180(crops[idx]);
                }
            }
            api->ReleaseValue(outTensor);
        }
    }

    std::vector<std::pair<QString, float>> runRec(const std::vector<RgbImage>& crops) {
        constexpr int kBatch = 6;
        constexpr int kH = 48;
        constexpr float kBaseRatio = 320.0f / 48.0f;
        const int n = static_cast<int>(crops.size());
        std::vector<std::pair<QString, float>> results(static_cast<size_t>(n));
        if (n == 0) return results;

        std::vector<int> order(static_cast<size_t>(n));
        std::iota(order.begin(), order.end(), 0);
        std::sort(order.begin(), order.end(), [&](int a, int b) {
            const float ra = static_cast<float>(crops[a].w) / std::max(1, crops[a].h);
            const float rb = static_cast<float>(crops[b].w) / std::max(1, crops[b].h);
            return ra < rb;
        });

        for (int beg = 0; beg < n; beg += kBatch) {
            const int end = std::min(n, beg + kBatch);
            const int bs = end - beg;
            float maxWh = kBaseRatio;
            for (int i = 0; i < bs; ++i) {
                const auto& c = crops[order[static_cast<size_t>(beg + i)]];
                maxWh = std::max(maxWh, static_cast<float>(c.w) / std::max(1, c.h));
            }
            const int imgW = std::max(1, static_cast<int>(kH * maxWh));
            std::vector<float> batch(static_cast<size_t>(bs) * 3 * kH * imgW, 0.0f);
            for (int i = 0; i < bs; ++i) {
                const auto& c = crops[order[static_cast<size_t>(beg + i)]];
                const float ratio = static_cast<float>(c.w) / std::max(1, c.h);
                const int rw = std::min(imgW, std::max(1, static_cast<int>(std::ceil(kH * ratio))));
                const RgbImage resized = resizeBilinear(c, rw, kH);
                packNormalizedImageCHW(resized, batch.data() + static_cast<size_t>(i) * 3 * kH * imgW, imgW, kH, rw);
            }

            const int64_t dims[4] = {bs, 3, kH, imgW};
            OrtValue* inTensor = nullptr;
            checkOrt(api, api->CreateTensorWithDataAsOrtValue(
                memInfo, batch.data(), batch.size() * sizeof(float),
                dims, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &inTensor), "Rec input tensor");
            const char* inNames[1] = {rec.inputName.c_str()};
            const char* outNames[1] = {rec.outputName.c_str()};
            OrtValue* outTensor = nullptr;
            const OrtStatus* st = api->Run(rec.ptr, nullptr, inNames, &inTensor, 1, outNames, 1, &outTensor);
            api->ReleaseValue(inTensor);
            checkOrt(api, const_cast<OrtStatus*>(st), "Rec Run");

            OrtTensorTypeAndShapeInfo* info = nullptr;
            checkOrt(api, api->GetTensorTypeAndShape(outTensor, &info), "Rec GetTensorTypeAndShape");
            std::vector<int64_t> outShape(3, 1);
            checkOrt(api, api->GetDimensions(info, outShape.data(), outShape.size()), "Rec GetDimensions");
            api->ReleaseTensorTypeAndShapeInfo(info);
            const int timeSteps = static_cast<int>(outShape[1]);
            const int numClasses = static_cast<int>(outShape[2]);

            float* outData = nullptr;
            checkOrt(api, api->GetTensorMutableData(outTensor, reinterpret_cast<void**>(&outData)), "Rec GetData");
            for (int i = 0; i < bs; ++i) {
                QString text;
                double probSum = 0.0;
                int probCount = 0;
                int prevIdx = -1;
                const float* seq = outData + static_cast<size_t>(i) * timeSteps * numClasses;
                for (int t = 0; t < timeSteps; ++t) {
                    const float* row = seq + static_cast<size_t>(t) * numClasses;
                    int bestIdx = 0;
                    float bestProb = row[0];
                    for (int c = 1; c < numClasses; ++c) {
                        if (row[c] > bestProb) {
                            bestProb = row[c];
                            bestIdx = c;
                        }
                    }
                    if (bestIdx != 0 && bestIdx != prevIdx) {
                        if (bestIdx < static_cast<int>(charset.size())) {
                            text.append(charset[static_cast<size_t>(bestIdx)]);
                        }
                        probSum += static_cast<double>(bestProb);
                        ++probCount;
                    }
                    prevIdx = bestIdx;
                }
                const float meanScore = probCount > 0 ? static_cast<float>(probSum / probCount) : 0.0f;
                results[order[static_cast<size_t>(beg + i)]] = {text, meanScore};
            }
            api->ReleaseValue(outTensor);
        }
        return results;
    }

    std::vector<OcrItem> recognizeTile(const RgbImage& tile) {
        if (tile.empty()) return {};
        RgbImage work = tile;
        const int origW = tile.w;
        const int origH = tile.h;
        if (std::max(work.w, work.h) > 2000) {
            const float r = 2000.0f / static_cast<float>(std::max(work.w, work.h));
            work = resizeBilinear(work, std::max(1, static_cast<int>(work.w * r)), std::max(1, static_cast<int>(work.h * r)));
        }
        if (std::min(work.w, work.h) < 30) {
            const float r = 30.0f / static_cast<float>(std::min(work.w, work.h));
            work = resizeBilinear(work, std::max(1, static_cast<int>(work.w * r)), std::max(1, static_cast<int>(work.h * r)));
        }
        const float scaleX = static_cast<float>(origW) / static_cast<float>(work.w);
        const float scaleY = static_cast<float>(origH) / static_cast<float>(work.h);

        const auto quads = runDet(work);
        if (quads.empty()) return {};

        std::vector<RgbImage> crops;
        crops.reserve(quads.size());
        for (const auto& q : quads) {
            crops.push_back(cropOrientedQuad(work, q));
        }

        runCls(crops);
        const auto recRes = runRec(crops);

        std::vector<OcrItem> items;
        for (size_t i = 0; i < quads.size(); ++i) {
            const auto& [txt, score] = recRes[i];
            if (txt.trimmed().isEmpty() || score < 0.5f) continue;
            const auto& q = quads[i];
            float x0 = q.p[0].x, x1 = q.p[0].x, y0 = q.p[0].y, y1 = q.p[0].y;
            for (int k = 1; k < 4; ++k) {
                x0 = std::min(x0, q.p[k].x);
                x1 = std::max(x1, q.p[k].x);
                y0 = std::min(y0, q.p[k].y);
                y1 = std::max(y1, q.p[k].y);
            }
            items.push_back({x0 * scaleX, y0 * scaleY, x1 * scaleX, y1 * scaleY, txt});
        }
        return items;
    }
};

OnnxOcrEngine::OnnxOcrEngine() : impl_(std::make_unique<Impl>()) {}
OnnxOcrEngine::~OnnxOcrEngine() = default;

void OnnxOcrEngine::initialize() {
    const QString ortPath = findOrtDll();
    const QString ortDir = QFileInfo(ortPath).absolutePath();
    if (QFile::exists(ortPath)) {
        SetDllDirectoryW(QDir::toNativeSeparators(ortDir).toStdWString().c_str());
    }
    impl_->dll = LoadLibraryW(QDir::toNativeSeparators(ortPath).toStdWString().c_str());
    if (!impl_->dll) {
        fail(trKo("onnxruntime.dll을 로드할 수 없습니다: %1").arg(ortPath));
    }
    using GetApiBaseFn = const OrtApiBase* (ORT_API_CALL*)();
    auto getApiBase = reinterpret_cast<GetApiBaseFn>(GetProcAddress(impl_->dll, "OrtGetApiBase"));
    if (!getApiBase) {
        fail(trKo("OrtGetApiBase 심볼을 찾을 수 없습니다."));
    }
    impl_->api = getApiBase()->GetApi(ORT_API_VERSION);
    if (!impl_->api) {
        fail(trKo("ONNX Runtime API v%1을 초기화할 수 없습니다.").arg(ORT_API_VERSION));
    }

    auto* api = impl_->api;
    checkOrt(api, api->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "leaflet_ocr", &impl_->env), "CreateEnv");
    checkOrt(api, api->CreateSessionOptions(&impl_->opts), "CreateSessionOptions");
    checkOrt(api, api->DisableCpuMemArena(impl_->opts), "DisableCpuMemArena");
    const int hw = static_cast<int>(std::thread::hardware_concurrency());
    checkOrt(api, api->SetIntraOpNumThreads(impl_->opts, std::clamp(hw / 2, 1, 4)), "SetIntraOpNumThreads");
    checkOrt(api, api->SetSessionGraphOptimizationLevel(impl_->opts, ORT_ENABLE_ALL), "SetSessionGraphOptimizationLevel");
    checkOrt(api, api->GetAllocatorWithDefaultOptions(&impl_->alloc), "GetAllocatorWithDefaultOptions");
    checkOrt(api, api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &impl_->memInfo), "CreateCpuMemoryInfo");

    impl_->det.api = api;
    impl_->cls.api = api;
    impl_->rec.api = api;

    impl_->det.load(impl_->env, impl_->opts, impl_->alloc, findModelFile(QStringLiteral("PP-OCRv6_det_small.onnx")));
    impl_->cls.load(impl_->env, impl_->opts, impl_->alloc, findModelFile(QStringLiteral("ch_ppocr_mobile_v2.0_cls_mobile.onnx")));
    impl_->rec.load(impl_->env, impl_->opts, impl_->alloc, findModelFile(QStringLiteral("korean_PP-OCRv5_rec_mobile.onnx")));

    // Load embedded character dictionary from Korean rec model metadata.
    OrtModelMetadata* meta = nullptr;
    checkOrt(api, api->SessionGetModelMetadata(impl_->rec.ptr, &meta), "SessionGetModelMetadata");
    char* charsRaw = nullptr;
    checkOrt(api, api->ModelMetadataLookupCustomMetadataMap(meta, impl_->alloc, "character", &charsRaw), "Lookup character metadata");
    api->ReleaseModelMetadata(meta);
    if (!charsRaw) {
        fail(trKo("OCR 인식 모델에 character 사전 메타데이터가 없습니다."));
    }
    const QString charsStr = QString::fromUtf8(charsRaw);
    api->AllocatorFree(impl_->alloc, charsRaw);

    impl_->charset.clear();
    impl_->charset.push_back(QStringLiteral("blank")); // index 0 = CTC blank
    for (const QString& line : charsStr.split(QLatin1Char('\n'))) {
        QString cleaned = line;
        if (cleaned.endsWith(QLatin1Char('\r'))) cleaned.chop(1);
        if (!cleaned.isEmpty()) impl_->charset.push_back(cleaned);
    }
    impl_->charset.push_back(QStringLiteral(" ")); // space appended after dictionary
}

std::vector<OcrItem> OnnxOcrEngine::recognizePage(const RgbImage& pageImg, double zoom, bool preprocess) {
    if (pageImg.empty()) return {};
    RgbImage work = pageImg;
    const float deskewDeg = preprocess ? preprocessScan(work) : 0.0f;

    const int h = work.h;
    const int w = work.w;
    const auto gutter = findColumnGutter(work);
    std::vector<std::pair<int, int>> xRanges;
    if (!gutter.has_value()) {
        xRanges.emplace_back(0, w);
    } else {
        const int pad = std::min(200, std::max(20, w / 20));
        xRanges.emplace_back(0, std::min(w, *gutter + pad));
        xRanges.emplace_back(std::max(0, *gutter - pad), w);
    }
    const std::vector<int> yStarts = (h > 3000) ? tileStarts(h, 2200, 200) : std::vector<int>{0};

    std::vector<OcrItem> found;
    if (!gutter.has_value() && yStarts.size() == 1) {
        found = impl_->recognizeTile(work);
    } else {
        for (const auto& [x0, x1] : xRanges) { // left column before right column
            for (const int y0 : yStarts) {
                const int y1 = (yStarts.size() == 1) ? h : std::min(h, y0 + 2200);
                const RgbImage tile = cropSubImage(work, x0, y0, x1, y1);
                for (const auto& it : impl_->recognizeTile(tile)) {
                    if (it.text.trimmed().isEmpty()) continue;
                    found.push_back({
                        std::max(0.0f, it.x0 + static_cast<float>(x0)),
                        std::max(0.0f, it.y0 + static_cast<float>(y0)),
                        std::min(static_cast<float>(w), it.x1 + static_cast<float>(x0)),
                        std::min(static_cast<float>(h), it.y1 + static_cast<float>(y0)),
                        it.text,
                    });
                }
            }
        }
        found = mergeOcrItems(found);
    }

    if (std::fabs(deskewDeg) > 1e-4f) {
        unrotateOcrItems(found, w, h, deskewDeg);
    }

    const double invZoom = (zoom > 0.0) ? (1.0 / zoom) : 1.0;
    for (auto& it : found) {
        it.x0 = static_cast<float>(it.x0 * invZoom);
        it.y0 = static_cast<float>(it.y0 * invZoom);
        it.x1 = static_cast<float>(it.x1 * invZoom);
        it.y1 = static_cast<float>(it.y1 * invZoom);
    }
    return found;
}

} // namespace leaflet::ocr
