#include "ocr_image_ops.h"

#include <QStringList>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>

namespace leaflet::ocr {

namespace {

constexpr float kPi = 3.14159265358979323846f;

inline float dist2f(Point2f a, Point2f b) noexcept {
    const float dx = a.x - b.x;
    const float dy = a.y - b.y;
    return std::sqrt(dx * dx + dy * dy);
}

inline uint8_t clampByte(float v) noexcept {
    if (v <= 0.0f) return 0;
    if (v >= 255.0f) return 255;
    return static_cast<uint8_t>(std::lround(v));
}

void sampleBilinearRgb(const RgbImage& src, float sx, float sy, float out[3]) noexcept {
    const float cx = std::clamp(sx, 0.0f, static_cast<float>(src.w - 1));
    const float cy = std::clamp(sy, 0.0f, static_cast<float>(src.h - 1));
    const int x0 = static_cast<int>(std::floor(cx));
    const int y0 = static_cast<int>(std::floor(cy));
    const int x1 = std::min(x0 + 1, src.w - 1);
    const int y1 = std::min(y0 + 1, src.h - 1);
    const float fx = cx - static_cast<float>(x0);
    const float fy = cy - static_cast<float>(y0);
    const float w00 = (1.0f - fx) * (1.0f - fy);
    const float w10 = fx * (1.0f - fy);
    const float w01 = (1.0f - fx) * fy;
    const float w11 = fx * fy;
    const uint8_t* p00 = src.data.data() + (static_cast<size_t>(y0) * src.w + x0) * 3;
    const uint8_t* p10 = src.data.data() + (static_cast<size_t>(y0) * src.w + x1) * 3;
    const uint8_t* p01 = src.data.data() + (static_cast<size_t>(y1) * src.w + x0) * 3;
    const uint8_t* p11 = src.data.data() + (static_cast<size_t>(y1) * src.w + x1) * 3;
    for (int c = 0; c < 3; ++c) {
        out[c] = w00 * p00[c] + w10 * p10[c] + w01 * p01[c] + w11 * p11[c];
    }
}

double cross(Point2f o, Point2f a, Point2f b) noexcept {
    return (static_cast<double>(a.x) - o.x) * (static_cast<double>(b.y) - o.y) -
           (static_cast<double>(a.y) - o.y) * (static_cast<double>(b.x) - o.x);
}

std::vector<Point2f> convexHull(std::vector<Point2f> pts) {
    if (pts.size() <= 2) return pts;
    std::sort(pts.begin(), pts.end(), [](const Point2f& a, const Point2f& b) {
        return a.x < b.x || (a.x == b.x && a.y < b.y);
    });
    pts.erase(std::unique(pts.begin(), pts.end(), [](const Point2f& a, const Point2f& b) {
        return a.x == b.x && a.y == b.y;
    }), pts.end());
    if (pts.size() <= 2) return pts;

    std::vector<Point2f> lower;
    std::vector<Point2f> upper;
    for (const auto& p : pts) {
        while (lower.size() >= 2 && cross(lower[lower.size() - 2], lower.back(), p) <= 0.0) {
            lower.pop_back();
        }
        lower.push_back(p);
    }
    for (auto it = pts.rbegin(); it != pts.rend(); ++it) {
        while (upper.size() >= 2 && cross(upper[upper.size() - 2], upper.back(), *it) <= 0.0) {
            upper.pop_back();
        }
        upper.push_back(*it);
    }
    lower.pop_back();
    upper.pop_back();
    lower.insert(lower.end(), upper.begin(), upper.end());
    return lower;
}

Quad orderPointsClockwise(const Point2f in[4]) {
    std::array<Point2f, 4> pts = {in[0], in[1], in[2], in[3]};
    std::sort(pts.begin(), pts.end(), [](const Point2f& a, const Point2f& b) {
        return a.x < b.x || (a.x == b.x && a.y < b.y);
    });
    Point2f tl = pts[0], bl = pts[1];
    if (tl.y > bl.y) std::swap(tl, bl);
    Point2f tr = pts[2], br = pts[3];
    if (tr.y > br.y) std::swap(tr, br);
    return Quad{{tl, tr, br, bl}};
}

float boxIou(const OcrItem& a, const OcrItem& b) noexcept {
    const float x0 = std::max(a.x0, b.x0);
    const float y0 = std::max(a.y0, b.y0);
    const float x1 = std::min(a.x1, b.x1);
    const float y1 = std::min(a.y1, b.y1);
    const float inter = std::max(0.0f, x1 - x0) * std::max(0.0f, y1 - y0);
    if (inter <= 0.0f) return 0.0f;
    const float aa = std::max(0.0f, a.x1 - a.x0) * std::max(0.0f, a.y1 - a.y0);
    const float ab = std::max(0.0f, b.x1 - b.x0) * std::max(0.0f, b.y1 - b.y0);
    return inter / std::max(1e-9f, aa + ab - inter);
}

QString collapseWhitespace(const QString& s) {
    return s.simplified();
}

void rotateImageAroundCenter(RgbImage& img, float angleDeg) {
    const float rad = -angleDeg * kPi / 180.0f;
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    const float cx = static_cast<float>(img.w - 1) * 0.5f;
    const float cy = static_cast<float>(img.h - 1) * 0.5f;
    RgbImage out;
    out.w = img.w;
    out.h = img.h;
    out.data.resize(img.data.size());
    float rgb[3];
    for (int y = 0; y < img.h; ++y) {
        const float dy = static_cast<float>(y) - cy;
        uint8_t* dst = out.data.data() + static_cast<size_t>(y) * img.w * 3;
        for (int x = 0; x < img.w; ++x) {
            const float dx = static_cast<float>(x) - cx;
            const float sx = cx + dx * c + dy * s;
            const float sy = cy - dx * s + dy * c;
            sampleBilinearRgb(img, sx, sy, rgb);
            dst[x * 3 + 0] = clampByte(rgb[0]);
            dst[x * 3 + 1] = clampByte(rgb[1]);
            dst[x * 3 + 2] = clampByte(rgb[2]);
        }
    }
    img = std::move(out);
}

void applyClaheGrayScale(RgbImage& img, const std::vector<uint8_t>& gray, float clipLimit) {
    constexpr int kTiles = 8;
    const int w = img.w;
    const int h = img.h;
    if (w < kTiles * 2 || h < kTiles * 2) return;

    // Build clipped, normalized CDF LUT for each 8x8 tile.
    std::array<std::array<float, 256>, kTiles * kTiles> cdfs{};
    for (int ty = 0; ty < kTiles; ++ty) {
        const int y0 = ty * h / kTiles;
        const int y1 = (ty + 1) * h / kTiles;
        for (int tx = 0; tx < kTiles; ++tx) {
            const int x0 = tx * w / kTiles;
            const int x1 = (tx + 1) * w / kTiles;
            std::array<int, 256> hist{};
            int total = 0;
            for (int y = y0; y < y1; ++y) {
                const uint8_t* row = gray.data() + static_cast<size_t>(y) * w;
                for (int x = x0; x < x1; ++x) {
                    ++hist[row[x]];
                    ++total;
                }
            }
            if (total <= 0) continue;
            const int limit = std::max(1, static_cast<int>(clipLimit * static_cast<float>(total) / 256.0f));
            int excess = 0;
            for (int i = 0; i < 256; ++i) {
                if (hist[i] > limit) {
                    excess += hist[i] - limit;
                    hist[i] = limit;
                }
            }
            const int add = excess / 256;
            const int rem = excess % 256;
            for (int i = 0; i < 256; ++i) {
                hist[i] += add + (i < rem ? 1 : 0);
            }
            auto& cdf = cdfs[ty * kTiles + tx];
            int acc = 0;
            for (int i = 0; i < 256; ++i) {
                acc += hist[i];
                cdf[i] = 255.0f * static_cast<float>(acc) / static_cast<float>(total);
            }
        }
    }

    const float tileW = static_cast<float>(w) / kTiles;
    const float tileH = static_cast<float>(h) / kTiles;
    for (int y = 0; y < h; ++y) {
        const float fy = (static_cast<float>(y) + 0.5f) / tileH - 0.5f;
        const int ty0 = std::clamp(static_cast<int>(std::floor(fy)), 0, kTiles - 1);
        const int ty1 = std::min(ty0 + 1, kTiles - 1);
        const float wy = std::clamp(fy - static_cast<float>(ty0), 0.0f, 1.0f);
        uint8_t* row = img.data.data() + static_cast<size_t>(y) * w * 3;
        const uint8_t* gRow = gray.data() + static_cast<size_t>(y) * w;
        for (int x = 0; x < w; ++x) {
            const float fx = (static_cast<float>(x) + 0.5f) / tileW - 0.5f;
            const int tx0 = std::clamp(static_cast<int>(std::floor(fx)), 0, kTiles - 1);
            const int tx1 = std::min(tx0 + 1, kTiles - 1);
            const float wx = std::clamp(fx - static_cast<float>(tx0), 0.0f, 1.0f);
            const int g = gRow[x];
            const float c00 = cdfs[ty0 * kTiles + tx0][g];
            const float c10 = cdfs[ty0 * kTiles + tx1][g];
            const float c01 = cdfs[ty1 * kTiles + tx0][g];
            const float c11 = cdfs[ty1 * kTiles + tx1][g];
            const float top = c00 + (c10 - c00) * wx;
            const float bot = c01 + (c11 - c01) * wx;
            const float newG = top + (bot - top) * wy;
            if (g > 0) {
                const float scale = std::clamp(newG / static_cast<float>(g), 0.2f, 4.0f);
                row[x * 3 + 0] = clampByte(row[x * 3 + 0] * scale);
                row[x * 3 + 1] = clampByte(row[x * 3 + 1] * scale);
                row[x * 3 + 2] = clampByte(row[x * 3 + 2] * scale);
            } else {
                const uint8_t v = clampByte(newG);
                row[x * 3 + 0] = v;
                row[x * 3 + 1] = v;
                row[x * 3 + 2] = v;
            }
        }
    }
}

void applyUnsharpMask(RgbImage& img, float sigma = 3.0f) {
    const int w = img.w;
    const int h = img.h;
    const int radius = std::min(9, std::max(1, static_cast<int>(std::ceil(sigma * 3.0f))));
    std::vector<float> kernel(static_cast<size_t>(radius * 2 + 1));
    float sum = 0.0f;
    for (int i = -radius; i <= radius; ++i) {
        const float v = std::exp(-static_cast<float>(i * i) / (2.0f * sigma * sigma));
        kernel[static_cast<size_t>(i + radius)] = v;
        sum += v;
    }
    for (float& k : kernel) k /= sum;

    std::vector<float> horiz(static_cast<size_t>(w) * h * 3);
    for (int y = 0; y < h; ++y) {
        const uint8_t* src = img.data.data() + static_cast<size_t>(y) * w * 3;
        float* dst = horiz.data() + static_cast<size_t>(y) * w * 3;
        for (int x = 0; x < w; ++x) {
            float acc0 = 0.0f, acc1 = 0.0f, acc2 = 0.0f;
            for (int k = -radius; k <= radius; ++k) {
                const int sx = std::clamp(x + k, 0, w - 1);
                const float wt = kernel[static_cast<size_t>(k + radius)];
                acc0 += wt * src[sx * 3 + 0];
                acc1 += wt * src[sx * 3 + 1];
                acc2 += wt * src[sx * 3 + 2];
            }
            dst[x * 3 + 0] = acc0;
            dst[x * 3 + 1] = acc1;
            dst[x * 3 + 2] = acc2;
        }
    }

    for (int y = 0; y < h; ++y) {
        uint8_t* dst = img.data.data() + static_cast<size_t>(y) * w * 3;
        for (int x = 0; x < w; ++x) {
            float acc0 = 0.0f, acc1 = 0.0f, acc2 = 0.0f;
            for (int k = -radius; k <= radius; ++k) {
                const int sy = std::clamp(y + k, 0, h - 1);
                const float wt = kernel[static_cast<size_t>(k + radius)];
                const float* row = horiz.data() + (static_cast<size_t>(sy) * w + x) * 3;
                acc0 += wt * row[0];
                acc1 += wt * row[1];
                acc2 += wt * row[2];
            }
            dst[x * 3 + 0] = clampByte(1.5f * dst[x * 3 + 0] - 0.5f * acc0);
            dst[x * 3 + 1] = clampByte(1.5f * dst[x * 3 + 1] - 0.5f * acc1);
            dst[x * 3 + 2] = clampByte(1.5f * dst[x * 3 + 2] - 0.5f * acc2);
        }
    }
}

float boxScoreFast(const float* probMap, int mapW, int mapH, const Quad& q) noexcept {
    float minX = q.p[0].x, maxX = q.p[0].x, minY = q.p[0].y, maxY = q.p[0].y;
    for (int i = 1; i < 4; ++i) {
        minX = std::min(minX, q.p[i].x);
        maxX = std::max(maxX, q.p[i].x);
        minY = std::min(minY, q.p[i].y);
        maxY = std::max(maxY, q.p[i].y);
    }
    const int x0 = std::clamp(static_cast<int>(std::floor(minX)), 0, mapW - 1);
    const int x1 = std::clamp(static_cast<int>(std::ceil(maxX)), 0, mapW - 1);
    const int y0 = std::clamp(static_cast<int>(std::floor(minY)), 0, mapH - 1);
    const int y1 = std::clamp(static_cast<int>(std::ceil(maxY)), 0, mapH - 1);

    // Ensure consistent winding sign for half-plane inside test.
    double area2 = 0.0;
    for (int i = 0; i < 4; ++i) {
        const Point2f& a = q.p[i];
        const Point2f& b = q.p[(i + 1) % 4];
        area2 += static_cast<double>(a.x) * b.y - static_cast<double>(b.x) * a.y;
    }
    const double sign = (area2 >= 0.0) ? 1.0 : -1.0;

    double sum = 0.0;
    int count = 0;
    for (int y = y0; y <= y1; ++y) {
        const float py = static_cast<float>(y) + 0.5f;
        const float* row = probMap + static_cast<size_t>(y) * mapW;
        for (int x = x0; x <= x1; ++x) {
            const float px = static_cast<float>(x) + 0.5f;
            bool inside = true;
            for (int i = 0; i < 4; ++i) {
                const Point2f& a = q.p[i];
                const Point2f& b = q.p[(i + 1) % 4];
                const double c = (static_cast<double>(b.x) - a.x) * (static_cast<double>(py) - a.y) -
                                 (static_cast<double>(b.y) - a.y) * (static_cast<double>(px) - a.x);
                if (c * sign < -1e-4) {
                    inside = false;
                    break;
                }
            }
            if (inside) {
                sum += static_cast<double>(row[x]);
                ++count;
            }
        }
    }
    return count > 0 ? static_cast<float>(sum / static_cast<double>(count)) : 0.0f;
}

} // namespace

std::vector<uint8_t> rgbToGray(const RgbImage& img) {
    const size_t n = static_cast<size_t>(img.w) * img.h;
    std::vector<uint8_t> gray(n);
    const uint8_t* p = img.data.data();
    for (size_t i = 0; i < n; ++i) {
        gray[i] = static_cast<uint8_t>(
            std::lround(0.299f * p[i * 3 + 0] + 0.587f * p[i * 3 + 1] + 0.114f * p[i * 3 + 2]));
    }
    return gray;
}

int otsuThreshold(const uint8_t* gray, int w, int h) {
    const size_t total = static_cast<size_t>(w) * h;
    if (total == 0) return 0;
    std::array<double, 256> hist{};
    for (size_t i = 0; i < total; ++i) {
        hist[gray[i]] += 1.0;
    }
    double sumTotal = 0.0;
    for (int i = 0; i < 256; ++i) sumTotal += hist[i] * i;
    double weightBg = 0.0;
    double sumBg = 0.0;
    double bestScore = -1.0;
    int bestThresh = 0;
    for (int i = 0; i < 256; ++i) {
        weightBg += hist[i];
        if (weightBg <= 0.0) continue;
        const double weightFg = static_cast<double>(total) - weightBg;
        if (weightFg <= 0.0) break;
        sumBg += hist[i] * i;
        const double meanBg = sumBg / weightBg;
        const double meanFg = (sumTotal - sumBg) / weightFg;
        const double diff = meanBg - meanFg;
        const double score = weightBg * weightFg * diff * diff;
        if (score > bestScore) {
            bestScore = score;
            bestThresh = i;
        }
    }
    return bestThresh;
}

RgbImage resizeBilinear(const RgbImage& src, int dstW, int dstH) {
    dstW = std::max(1, dstW);
    dstH = std::max(1, dstH);
    RgbImage out;
    out.w = dstW;
    out.h = dstH;
    out.data.resize(static_cast<size_t>(dstW) * dstH * 3);
    if (src.empty()) return out;
    if (src.w == dstW && src.h == dstH) {
        out.data = src.data;
        return out;
    }
    const float sxScale = static_cast<float>(src.w) / static_cast<float>(dstW);
    const float syScale = static_cast<float>(src.h) / static_cast<float>(dstH);
    float rgb[3];
    for (int y = 0; y < dstH; ++y) {
        const float sy = (static_cast<float>(y) + 0.5f) * syScale - 0.5f;
        uint8_t* dst = out.data.data() + static_cast<size_t>(y) * dstW * 3;
        for (int x = 0; x < dstW; ++x) {
            const float sx = (static_cast<float>(x) + 0.5f) * sxScale - 0.5f;
            sampleBilinearRgb(src, sx, sy, rgb);
            dst[x * 3 + 0] = clampByte(rgb[0]);
            dst[x * 3 + 1] = clampByte(rgb[1]);
            dst[x * 3 + 2] = clampByte(rgb[2]);
        }
    }
    return out;
}

RgbImage rotate180(const RgbImage& src) {
    RgbImage out;
    out.w = src.w;
    out.h = src.h;
    out.data.resize(src.data.size());
    const size_t total = static_cast<size_t>(src.w) * src.h;
    for (size_t i = 0; i < total; ++i) {
        const size_t j = total - 1 - i;
        out.data[j * 3 + 0] = src.data[i * 3 + 0];
        out.data[j * 3 + 1] = src.data[i * 3 + 1];
        out.data[j * 3 + 2] = src.data[i * 3 + 2];
    }
    return out;
}

RgbImage rotate90CCW(const RgbImage& src) {
    RgbImage out;
    out.w = src.h;
    out.h = src.w;
    out.data.resize(src.data.size());
    for (int y = 0; y < src.h; ++y) {
        for (int x = 0; x < src.w; ++x) {
            const int nx = y;
            const int ny = src.w - 1 - x;
            const uint8_t* sp = src.data.data() + (static_cast<size_t>(y) * src.w + x) * 3;
            uint8_t* dp = out.data.data() + (static_cast<size_t>(ny) * out.w + nx) * 3;
            dp[0] = sp[0];
            dp[1] = sp[1];
            dp[2] = sp[2];
        }
    }
    return out;
}

RgbImage cropSubImage(const RgbImage& src, int x0, int y0, int x1, int y1) {
    x0 = std::clamp(x0, 0, src.w);
    y0 = std::clamp(y0, 0, src.h);
    x1 = std::clamp(x1, x0, src.w);
    y1 = std::clamp(y1, y0, src.h);
    RgbImage out;
    out.w = x1 - x0;
    out.h = y1 - y0;
    if (out.w <= 0 || out.h <= 0) return out;
    out.data.resize(static_cast<size_t>(out.w) * out.h * 3);
    for (int y = 0; y < out.h; ++y) {
        const uint8_t* sp = src.data.data() + (static_cast<size_t>(y0 + y) * src.w + x0) * 3;
        uint8_t* dp = out.data.data() + static_cast<size_t>(y) * out.w * 3;
        std::copy_n(sp, static_cast<size_t>(out.w) * 3, dp);
    }
    return out;
}

RgbImage cropOrientedQuad(const RgbImage& src, const Quad& q) {
    const int cropW = std::max(1, static_cast<int>(std::max(dist2f(q.p[0], q.p[1]), dist2f(q.p[2], q.p[3]))));
    const int cropH = std::max(1, static_cast<int>(std::max(dist2f(q.p[0], q.p[3]), dist2f(q.p[1], q.p[2]))));
    RgbImage out;
    out.w = cropW;
    out.h = cropH;
    out.data.resize(static_cast<size_t>(cropW) * cropH * 3);
    float rgb[3];
    for (int y = 0; y < cropH; ++y) {
        const float v = (cropH > 1) ? static_cast<float>(y) / static_cast<float>(cropH) : 0.0f;
        const Point2f left{q.p[0].x + (q.p[3].x - q.p[0].x) * v, q.p[0].y + (q.p[3].y - q.p[0].y) * v};
        const Point2f right{q.p[1].x + (q.p[2].x - q.p[1].x) * v, q.p[1].y + (q.p[2].y - q.p[1].y) * v};
        uint8_t* dst = out.data.data() + static_cast<size_t>(y) * cropW * 3;
        for (int x = 0; x < cropW; ++x) {
            const float u = (cropW > 1) ? static_cast<float>(x) / static_cast<float>(cropW) : 0.0f;
            const float sx = left.x + (right.x - left.x) * u;
            const float sy = left.y + (right.y - left.y) * u;
            sampleBilinearRgb(src, sx, sy, rgb);
            dst[x * 3 + 0] = clampByte(rgb[0]);
            dst[x * 3 + 1] = clampByte(rgb[1]);
            dst[x * 3 + 2] = clampByte(rgb[2]);
        }
    }
    if (static_cast<float>(out.h) / static_cast<float>(out.w) >= 1.5f) {
        out = rotate90CCW(out);
    }
    return out;
}

MinRect minAreaRect(const std::vector<Point2f>& pts) {
    MinRect res{};
    if (pts.empty()) return res;
    if (pts.size() == 1) {
        for (int i = 0; i < 4; ++i) res.quad.p[i] = pts[0];
        return res;
    }
    const auto hull = convexHull(pts);
    if (hull.size() == 1) {
        for (int i = 0; i < 4; ++i) res.quad.p[i] = hull[0];
        return res;
    }
    if (hull.size() == 2) {
        const Point2f a = hull[0], b = hull[1];
        const Point2f raw[4] = {a, b, b, a};
        res.quad = orderPointsClockwise(raw);
        res.minSide = 0.0f;
        res.angleDeg = std::atan2(b.y - a.y, b.x - a.x) * 180.0f / kPi;
        return res;
    }

    double bestArea = std::numeric_limits<double>::max();
    float bestMinSide = 0.0f;
    float bestAngleDeg = 0.0f;
    Point2f bestPts[4]{};

    const size_t n = hull.size();
    for (size_t i = 0; i < n; ++i) {
        const Point2f p0 = hull[i];
        const Point2f p1 = hull[(i + 1) % n];
        const double ex = static_cast<double>(p1.x) - p0.x;
        const double ey = static_cast<double>(p1.y) - p0.y;
        const double len = std::hypot(ex, ey);
        if (len < 1e-9) continue;
        const double ux = ex / len;
        const double uy = ey / len;
        const double vx = -uy;
        const double vy = ux;

        double minU = std::numeric_limits<double>::max();
        double maxU = std::numeric_limits<double>::lowest();
        double minV = std::numeric_limits<double>::max();
        double maxV = std::numeric_limits<double>::lowest();
        for (const auto& p : hull) {
            const double pu = p.x * ux + p.y * uy;
            const double pv = p.x * vx + p.y * vy;
            minU = std::min(minU, pu);
            maxU = std::max(maxU, pu);
            minV = std::min(minV, pv);
            maxV = std::max(maxV, pv);
        }
        const double w = maxU - minU;
        const double h = maxV - minV;
        const double area = w * h;
        if (area < bestArea) {
            bestArea = area;
            bestMinSide = static_cast<float>(std::min(w, h));
            bestPts[0] = {static_cast<float>(minU * ux + minV * vx), static_cast<float>(minU * uy + minV * vy)};
            bestPts[1] = {static_cast<float>(maxU * ux + minV * vx), static_cast<float>(maxU * uy + minV * vy)};
            bestPts[2] = {static_cast<float>(maxU * ux + maxV * vx), static_cast<float>(maxU * uy + maxV * vy)};
            bestPts[3] = {static_cast<float>(minU * ux + maxV * vx), static_cast<float>(minU * uy + maxV * vy)};
            double ang = std::atan2(uy, ux) * 180.0 / kPi;
            while (ang < -45.0) ang += 90.0;
            while (ang > 45.0) ang -= 90.0;
            bestAngleDeg = static_cast<float>(ang);
        }
    }

    res.quad = orderPointsClockwise(bestPts);
    res.minSide = bestMinSide;
    res.angleDeg = bestAngleDeg;
    return res;
}

void applyBrightnessContrast(RgbImage& img, int brightness, int contrast) {
    brightness = std::clamp(brightness, -100, 100);
    contrast = std::clamp(contrast, -100, 100);
    if (img.empty() || (brightness == 0 && contrast == 0)) return;

    const double factor = (contrast >= 0)
                              ? (1.0 + (contrast / 100.0) * 1.5)
                              : std::max(0.15, 1.0 + (contrast / 100.0) * 0.85);
    const double offset = brightness * 1.28;
    std::array<uint8_t, 256> lut{};
    for (int v = 0; v < 256; ++v) {
        const long mapped = std::lround((static_cast<double>(v) - 128.0) * factor + 128.0 + offset);
        lut[static_cast<size_t>(v)] = static_cast<uint8_t>(std::clamp(mapped, 0L, 255L));
    }
    for (uint8_t& px : img.data) {
        px = lut[px];
    }
}

float preprocessScan(RgbImage& img) {
    if (img.empty() || img.w < 16 || img.h < 16) return 0.0f;

    float appliedDeskewDeg = 0.0f;
    // 1. Deskew using downsampled foreground mask for speed on 5100px pages.
    {
        const int step = std::max(1, std::max(img.w, img.h) / 1000);
        const int dw = (img.w + step - 1) / step;
        const int dh = (img.h + step - 1) / step;
        std::vector<uint8_t> dgray(static_cast<size_t>(dw) * dh);
        for (int y = 0; y < dh; ++y) {
            const int sy = std::min(y * step, img.h - 1);
            const uint8_t* row = img.data.data() + static_cast<size_t>(sy) * img.w * 3;
            for (int x = 0; x < dw; ++x) {
                const int sx = std::min(x * step, img.w - 1);
                dgray[static_cast<size_t>(y) * dw + x] = static_cast<uint8_t>(
                    std::lround(0.299f * row[sx * 3 + 0] + 0.587f * row[sx * 3 + 1] + 0.114f * row[sx * 3 + 2]));
            }
        }
        const int thr = otsuThreshold(dgray.data(), dw, dh);
        std::vector<Point2f> fg;
        fg.reserve(4096);
        for (int y = 0; y < dh; ++y) {
            for (int x = 0; x < dw; ++x) {
                if (dgray[static_cast<size_t>(y) * dw + x] <= thr) {
                    fg.push_back({static_cast<float>(x), static_cast<float>(y)});
                }
            }
        }
        if (fg.size() >= 100) {
            const MinRect mr = minAreaRect(fg);
            if (std::fabs(mr.angleDeg) >= 0.3f && std::fabs(mr.angleDeg) <= 5.0f) {
                rotateImageAroundCenter(img, mr.angleDeg);
                appliedDeskewDeg = mr.angleDeg;
            }
        }
    }

    // 2. Low-contrast boost (only for faded scans, never clean digital PDFs).
    {
        const auto gray = rgbToGray(img);
        std::array<int, 256> hist{};
        int gMin = 255, gMax = 0;
        double sum = 0.0;
        for (const uint8_t v : gray) {
            ++hist[v];
            if (v < gMin) gMin = v;
            if (v > gMax) gMax = v;
            sum += v;
        }
        const double total = static_cast<double>(gray.size());
        const double mean = sum / total;
        double var = 0.0;
        for (int i = 0; i < 256; ++i) {
            const double d = i - mean;
            var += hist[i] * d * d;
        }
        const double stdDev = std::sqrt(var / total);
        auto percentile = [&](double p) -> int {
            const double target = total * p;
            double acc = 0.0;
            for (int i = 0; i < 256; ++i) {
                acc += hist[i];
                if (acc >= target) return i;
            }
            return 255;
        };
        const int p02 = percentile(0.02);
        const int p98 = percentile(0.98);
        const bool cleanExtremes = (gMin < 40 && gMax > 245);
        if ((p98 - p02) < 110 && !cleanExtremes && stdDev > 3.0) {
            applyClaheGrayScale(img, gray, 1.6f);
        }
    }

    // 3. Unsharp mask.
    applyUnsharpMask(img, 3.0f);
    return appliedDeskewDeg;
}

void unrotateOcrItems(std::vector<OcrItem>& items, int imgW, int imgH, float angleDeg) {
    if (items.empty() || imgW <= 0 || imgH <= 0 || std::fabs(angleDeg) < 1e-4f) return;
    // rotateImageAroundCenter samples source (sx, sy) from destination (dx, dy) via:
    //   rad = -angleDeg * pi / 180
    //   sx = cx + dx * c + dy * s
    //   sy = cy - dx * s + dy * c
    // So any box found in the rotated (deskewed) image maps directly back to the
    // original unrotated image using that exact same formula!
    const float rad = -angleDeg * kPi / 180.0f;
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    const float cx = static_cast<float>(imgW - 1) * 0.5f;
    const float cy = static_cast<float>(imgH - 1) * 0.5f;
    const float maxW = static_cast<float>(imgW);
    const float maxH = static_cast<float>(imgH);

    for (auto& it : items) {
        const float corners[4][2] = {
            {it.x0, it.y0},
            {it.x1, it.y0},
            {it.x1, it.y1},
            {it.x0, it.y1},
        };
        float minX = std::numeric_limits<float>::max();
        float minY = std::numeric_limits<float>::max();
        float maxX = std::numeric_limits<float>::lowest();
        float maxY = std::numeric_limits<float>::lowest();
        for (const auto& pt : corners) {
            const float dx = pt[0] - cx;
            const float dy = pt[1] - cy;
            const float sx = cx + dx * c + dy * s;
            const float sy = cy - dx * s + dy * c;
            minX = std::min(minX, sx);
            minY = std::min(minY, sy);
            maxX = std::max(maxX, sx);
            maxY = std::max(maxY, sy);
        }
        it.x0 = std::clamp(minX, 0.0f, maxW);
        it.y0 = std::clamp(minY, 0.0f, maxH);
        it.x1 = std::clamp(maxX, 0.0f, maxW);
        it.y1 = std::clamp(maxY, 0.0f, maxH);
    }
}

std::optional<int> findColumnGutter(const RgbImage& img, int minWidth) {
    const int h = img.h;
    const int w = img.w;
    if (w < minWidth || h < 100) return std::nullopt;
    const int step = std::max(1, h / 1200);
    const int sh = (h + step - 1) / step;
    std::vector<uint8_t> gray(static_cast<size_t>(sh) * w);
    uint8_t gMin = 255, gMax = 0;
    for (int sy = 0; sy < sh; ++sy) {
        const int y = std::min(sy * step, h - 1);
        const uint8_t* src = img.data.data() + static_cast<size_t>(y) * w * 3;
        uint8_t* dst = gray.data() + static_cast<size_t>(sy) * w;
        for (int x = 0; x < w; ++x) {
            const uint8_t v = static_cast<uint8_t>((static_cast<int>(src[x * 3 + 0]) + src[x * 3 + 1] + src[x * 3 + 2]) / 3);
            dst[x] = v;
            if (v < gMin) gMin = v;
            if (v > gMax) gMax = v;
        }
    }
    if (gMin == gMax) return std::nullopt;
    const int thr = otsuThreshold(gray.data(), w, sh);

    // Multi-line check: a word space on a single line is not a column gutter.
    int bands = 0;
    bool prevInk = false;
    std::vector<double> ink(static_cast<size_t>(w), 0.0);
    for (int sy = 0; sy < sh; ++sy) {
        const uint8_t* row = gray.data() + static_cast<size_t>(sy) * w;
        int rowCount = 0;
        for (int x = 0; x < w; ++x) {
            if (row[x] <= thr) {
                ++rowCount;
                ink[static_cast<size_t>(x)] += 1.0;
            }
        }
        const bool curInk = (static_cast<double>(rowCount) / w) > 0.01;
        if (curInk && !prevInk) ++bands;
        prevInk = curInk;
    }
    if (bands < 2) return std::nullopt;
    for (double& v : ink) v /= static_cast<double>(sh);

    const int smoothN = std::max(7, w / 100);
    const int half = smoothN / 2;
    std::vector<double> smooth(static_cast<size_t>(w), 0.0);
    std::vector<double> prefix(static_cast<size_t>(w) + 1, 0.0);
    for (int x = 0; x < w; ++x) prefix[static_cast<size_t>(x) + 1] = prefix[static_cast<size_t>(x)] + ink[static_cast<size_t>(x)];
    for (int x = 0; x < w; ++x) {
        const int a = std::max(0, x - half);
        const int b = std::min(w, x + smoothN - half);
        smooth[static_cast<size_t>(x)] = (prefix[static_cast<size_t>(b)] - prefix[static_cast<size_t>(a)]) / static_cast<double>(smoothN);
    }

    const int c0 = static_cast<int>(w * 0.35);
    const int c1 = static_cast<int>(w * 0.65);
    std::vector<double> sides;
    for (int x = static_cast<int>(w * 0.12); x < c0; ++x) sides.push_back(smooth[static_cast<size_t>(x)]);
    for (int x = c1; x < static_cast<int>(w * 0.88); ++x) sides.push_back(smooth[static_cast<size_t>(x)]);
    double baseline = 0.0;
    if (!sides.empty()) {
        std::nth_element(sides.begin(), sides.begin() + sides.size() / 2, sides.end());
        baseline = sides[sides.size() / 2];
    }
    if (baseline < 0.002) return std::nullopt;

    int split = c0;
    double valley = smooth[static_cast<size_t>(c0)];
    for (int x = c0 + 1; x < c1; ++x) {
        if (smooth[static_cast<size_t>(x)] < valley) {
            valley = smooth[static_cast<size_t>(x)];
            split = x;
        }
    }
    if (valley > std::min(0.03, baseline * 0.45)) return std::nullopt;
    return split;
}

std::vector<int> tileStarts(int length, int size, int overlap) {
    if (length <= size) return {0};
    const int step = std::max(1, size - overlap);
    const int count = std::max(2, static_cast<int>(std::ceil(static_cast<double>(length - overlap) / step)));
    const double last = static_cast<double>(length - size);
    std::vector<int> out;
    out.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        out.push_back(static_cast<int>(std::lround(last * static_cast<double>(i) / static_cast<double>(count - 1))));
    }
    return out;
}

std::vector<OcrItem> mergeOcrItems(const std::vector<OcrItem>& items) {
    std::vector<OcrItem> merged;
    std::vector<QString> keys;
    for (const auto& item : items) {
        const QString key = collapseWhitespace(item.text);
        int dup = -1;
        for (int i = 0; i < static_cast<int>(merged.size()); ++i) {
            if (keys[static_cast<size_t>(i)] == key && boxIou(item, merged[static_cast<size_t>(i)]) >= 0.25f) {
                dup = i;
                break;
            }
        }
        if (dup < 0) {
            merged.push_back(item);
            keys.push_back(key);
            continue;
        }
        auto& old = merged[static_cast<size_t>(dup)];
        const float oldArea = std::max(0.0f, old.x1 - old.x0) * std::max(0.0f, old.y1 - old.y0);
        const float newArea = std::max(0.0f, item.x1 - item.x0) * std::max(0.0f, item.y1 - item.y0);
        if (newArea > oldArea) {
            old = item;
            keys[static_cast<size_t>(dup)] = key;
        }
    }
    return merged;
}

std::vector<Quad> dbPostProcess(
    const float* probMap,
    int mapW,
    int mapH,
    int srcW,
    int srcH,
    float thresh,
    float boxThresh,
    float unclipRatio,
    int maxCandidates,
    bool useDilation) {
    std::vector<Quad> results;
    if (!probMap || mapW <= 0 || mapH <= 0 || srcW <= 0 || srcH <= 0) return results;

    const size_t total = static_cast<size_t>(mapW) * mapH;
    std::vector<uint8_t> mask(total, 0);
    for (size_t i = 0; i < total; ++i) {
        if (probMap[i] > thresh) mask[i] = 1;
    }
    if (useDilation) {
        std::vector<uint8_t> dilated = mask;
        for (int y = 0; y < mapH; ++y) {
            for (int x = 0; x < mapW; ++x) {
                if (!mask[static_cast<size_t>(y) * mapW + x]) continue;
                dilated[static_cast<size_t>(y) * mapW + x] = 1;
                if (x + 1 < mapW) dilated[static_cast<size_t>(y) * mapW + (x + 1)] = 1;
                if (y + 1 < mapH) {
                    dilated[static_cast<size_t>(y + 1) * mapW + x] = 1;
                    if (x + 1 < mapW) dilated[static_cast<size_t>(y + 1) * mapW + (x + 1)] = 1;
                }
            }
        }
        mask = std::move(dilated);
    }

    std::vector<uint8_t> visited(total, 0);
    std::vector<int> queue;
    queue.reserve(1024);
    std::vector<Point2f> boundary;
    boundary.reserve(256);

    int candidates = 0;
    for (int y0 = 0; y0 < mapH && candidates < maxCandidates; ++y0) {
        for (int x0 = 0; x0 < mapW && candidates < maxCandidates; ++x0) {
            const size_t start = static_cast<size_t>(y0) * mapW + x0;
            if (!mask[start] || visited[start]) continue;

            queue.clear();
            boundary.clear();
            queue.push_back(static_cast<int>(start));
            visited[start] = 1;

            for (size_t qi = 0; qi < queue.size(); ++qi) {
                const int idx = queue[qi];
                const int x = idx % mapW;
                const int y = idx / mapW;
                bool isBorder = (x == 0 || y == 0 || x == mapW - 1 || y == mapH - 1);
                if (!isBorder) {
                    isBorder = !mask[static_cast<size_t>(y) * mapW + (x - 1)] ||
                               !mask[static_cast<size_t>(y) * mapW + (x + 1)] ||
                               !mask[static_cast<size_t>(y - 1) * mapW + x] ||
                               !mask[static_cast<size_t>(y + 1) * mapW + x];
                }
                if (isBorder) {
                    boundary.push_back({static_cast<float>(x), static_cast<float>(y)});
                }
                for (int dy = -1; dy <= 1; ++dy) {
                    const int ny = y + dy;
                    if (ny < 0 || ny >= mapH) continue;
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 && dy == 0) continue;
                        const int nx = x + dx;
                        if (nx < 0 || nx >= mapW) continue;
                        const size_t ni = static_cast<size_t>(ny) * mapW + nx;
                        if (mask[ni] && !visited[ni]) {
                            visited[ni] = 1;
                            queue.push_back(static_cast<int>(ni));
                        }
                    }
                }
            }

            if (boundary.size() < 4) continue;
            ++candidates;

            const MinRect mr = minAreaRect(boundary);
            if (mr.minSide < 3.0f) continue;

            const float score = boxScoreFast(probMap, mapW, mapH, mr.quad);
            if (score < boxThresh) continue;

            // Analytic rectangle unclip matching pyclipper area/perimeter ratio.
            const Point2f& p0 = mr.quad.p[0];
            const Point2f& p1 = mr.quad.p[1];
            const Point2f& p2 = mr.quad.p[2];
            const Point2f& p3 = mr.quad.p[3];
            const float bw = dist2f(p0, p1);
            const float bh = dist2f(p0, p3);
            if (bw < 1e-3f || bh < 1e-3f) continue;
            const float expand = (bw * bh * unclipRatio) / std::max(1e-6f, 2.0f * (bw + bh));
            if (std::min(bw + 2.0f * expand, bh + 2.0f * expand) < 5.0f) continue;

            const Point2f u{(p1.x - p0.x) / bw, (p1.y - p0.y) / bw};
            const Point2f v{(p3.x - p0.x) / bh, (p3.y - p0.y) / bh};
            const Point2f center{(p0.x + p1.x + p2.x + p3.x) * 0.25f,
                                 (p0.y + p1.y + p2.y + p3.y) * 0.25f};
            const float hw = bw * 0.5f + expand;
            const float hh = bh * 0.5f + expand;
            Point2f scaled[4] = {
                {center.x - u.x * hw - v.x * hh, center.y - u.y * hw - v.y * hh},
                {center.x + u.x * hw - v.x * hh, center.y + u.y * hw - v.y * hh},
                {center.x + u.x * hw + v.x * hh, center.y + u.y * hw + v.y * hh},
                {center.x - u.x * hw + v.x * hh, center.y - u.y * hw + v.y * hh},
            };
            const float sx = static_cast<float>(srcW) / static_cast<float>(mapW);
            const float sy = static_cast<float>(srcH) / static_cast<float>(mapH);
            for (int k = 0; k < 4; ++k) {
                scaled[k].x = std::clamp(std::round(scaled[k].x * sx), 0.0f, static_cast<float>(srcW - 1));
                scaled[k].y = std::clamp(std::round(scaled[k].y * sy), 0.0f, static_cast<float>(srcH - 1));
            }
            Quad q = orderPointsClockwise(scaled);
            const float rw = dist2f(q.p[0], q.p[1]);
            const float rh = dist2f(q.p[0], q.p[3]);
            if (rw <= 3.0f || rh <= 3.0f) continue;
            results.push_back(q);
        }
    }

    // Sort top-to-bottom, grouping lines within 10px vertically, then left-to-right.
    std::sort(results.begin(), results.end(), [](const Quad& a, const Quad& b) {
        if (std::fabs(a.p[0].y - b.p[0].y) < 10.0f) return a.p[0].x < b.p[0].x;
        return a.p[0].y < b.p[0].y;
    });
    return results;
}

} // namespace leaflet::ocr
