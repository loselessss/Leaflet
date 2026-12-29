#pragma once

#include <QString>

#include <cstdint>
#include <optional>
#include <vector>

namespace leaflet::ocr {

struct RgbImage {
    int w = 0;
    int h = 0;
    std::vector<uint8_t> data; // row-major RGB, size == w * h * 3

    bool empty() const noexcept { return w <= 0 || h <= 0 || data.empty(); }
    size_t stride() const noexcept { return static_cast<size_t>(w) * 3; }
};

struct Point2f {
    float x = 0.0f;
    float y = 0.0f;
};

struct Quad {
    Point2f p[4]{}; // ordered clockwise: tl, tr, br, bl
};

struct OcrItem {
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    QString text;
};

struct MinRect {
    Quad quad{};
    float minSide = 0.0f;
    float angleDeg = 0.0f;
};

std::vector<uint8_t> rgbToGray(const RgbImage& img);
int otsuThreshold(const uint8_t* gray, int w, int h);
RgbImage resizeBilinear(const RgbImage& src, int dstW, int dstH);
RgbImage rotate180(const RgbImage& src);
RgbImage rotate90CCW(const RgbImage& src);
RgbImage cropSubImage(const RgbImage& src, int x0, int y0, int x1, int y1);
RgbImage cropOrientedQuad(const RgbImage& src, const Quad& q);

MinRect minAreaRect(const std::vector<Point2f>& pts);
void applyBrightnessContrast(RgbImage& img, int brightness, int contrast);
float preprocessScan(RgbImage& img);
void unrotateOcrItems(std::vector<OcrItem>& items, int imgW, int imgH, float angleDeg);

std::optional<int> findColumnGutter(const RgbImage& img, int minWidth = 1600);
std::vector<int> tileStarts(int length, int size = 2200, int overlap = 200);
std::vector<OcrItem> mergeOcrItems(const std::vector<OcrItem>& items);

std::vector<Quad> dbPostProcess(
    const float* probMap,
    int mapW,
    int mapH,
    int srcW,
    int srcH,
    float thresh = 0.3f,
    float boxThresh = 0.5f,
    float unclipRatio = 1.6f,
    int maxCandidates = 1000,
    bool useDilation = true);

} // namespace leaflet::ocr
