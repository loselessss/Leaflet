#pragma once

#include "ocr_image_ops.h"

#include <QString>

#include <memory>
#include <vector>

namespace leaflet::ocr {

class OnnxOcrEngine {
public:
    OnnxOcrEngine();
    ~OnnxOcrEngine();
    OnnxOcrEngine(const OnnxOcrEngine&) = delete;
    OnnxOcrEngine& operator=(const OnnxOcrEngine&) = delete;

    // Initializes onnxruntime.dll and loads Det, Cls, and Korean Rec models.
    void initialize();

    // Runs optional preprocessing, 2-column/vertical tiling, and converts pixel boxes to PDF pt.
    std::vector<OcrItem> recognizePage(const RgbImage& pageImg, double zoom, bool preprocess);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace leaflet::ocr
