#include "nanotrack_tracker.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

namespace {

constexpr double kPi = 3.14159265358979323846;

inline uint8_t saturateCastU8(int v)
{
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

inline double changeRatio(double r)
{
    if (r <= 1e-9 || !std::isfinite(r)) return 1e6;
    return std::max(r, 1.0 / r);
}

inline double contextSize(double w, double h)
{
    const double pad = (w + h) * 0.5;
    const double prod = (w + pad) * (h + pad);
    return prod > 0.0 ? std::sqrt(prod) : 0.0;
}

inline double oneEuroAlpha(double cutoffHz, double dtSec)
{
    if (cutoffHz <= 0.0 || dtSec <= 0.0) return 1.0;
    const double tau = 1.0 / (2.0 * kPi * cutoffHz);
    return 1.0 / (1.0 + tau / dtSec);
}

double envDouble(const char *name, double fallback, double minVal, double maxVal)
{
    if (const char *s = std::getenv(name)) {
        char *end = nullptr;
        const double v = std::strtod(s, &end);
        if (end && end != s && std::isfinite(v) && v >= minVal && v <= maxVal) {
            return v;
        }
    }
    return fallback;
}

} // namespace

NanoTrackConfig NanoTrackConfig::rawReference()
{
    NanoTrackConfig c;
    c.lr = 0.385;
    c.enableSubCellDecode = false;
    c.enableOneEuroFilter = false;
    c.internalCropDeadbandPx = 0.0;
    c.minSizeUpdateScore = 0.0;
    return c;
}

NanoTrackConfig NanoTrackConfig::fromEnvironment()
{
    NanoTrackConfig c;
    if (const char *smooth = std::getenv("MHF_NANOTRACK_SMOOTH")) {
        if (std::strcmp(smooth, "0") == 0) {
            return rawReference();
        }
    }
    c.lr = envDouble("MHF_NANOTRACK_LR", c.lr, 0.01, 1.0);
    c.posMinCutoffHz = envDouble("MHF_NANOTRACK_MIN_CUTOFF", c.posMinCutoffHz, 0.1, 30.0);
    c.posBeta = envDouble("MHF_NANOTRACK_BETA", c.posBeta, 0.0, 2.0);
    c.sizeMinCutoffHz = envDouble("MHF_NANOTRACK_SIZE_CUTOFF", c.sizeMinCutoffHz, 0.05, 10.0);
    return c;
}

void OneEuroFilter1D::reset()
{
    initialized_ = false;
    xPrev_ = 0.0;
    dxPrev_ = 0.0;
}

double OneEuroFilter1D::filter(double value,
                               double dtSec,
                               double minCutoffHz,
                               double beta,
                               double derivCutoffHz)
{
    if (!initialized_ || dtSec <= 0.0) {
        initialized_ = true;
        xPrev_ = value;
        dxPrev_ = 0.0;
        return value;
    }
    const double aD = oneEuroAlpha(derivCutoffHz, dtSec);
    const double dx = (value - xPrev_) / dtSec;
    const double dxHat = aD * dx + (1.0 - aD) * dxPrev_;

    const double cutoff = minCutoffHz + beta * std::abs(dxHat);
    const double aX = oneEuroAlpha(cutoff, dtSec);
    const double xHat = aX * value + (1.0 - aX) * xPrev_;

    xPrev_ = xHat;
    dxPrev_ = dxHat;
    return xHat;
}

NanoTrackLossPolicy::NanoTrackLossPolicy(float publishThreshold,
                                         float recoverThreshold,
                                         int maxLowStreak)
    : publishThreshold_(publishThreshold),
      recoverThreshold_(recoverThreshold),
      maxLowStreak_(maxLowStreak)
{
}

void NanoTrackLossPolicy::reset()
{
    lowStreak_ = 0;
    lost_ = false;
}

NanoTrackLossDecision NanoTrackLossPolicy::observe(bool valid, float confidence)
{
    if (!valid || !std::isfinite(confidence)) {
        ++lowStreak_;
        if (lowStreak_ >= maxLowStreak_) lost_ = true;
        return {false, lost_};
    }

    if (lost_) {
        if (confidence >= recoverThreshold_) {
            lost_ = false;
            lowStreak_ = 0;
            return {true, false};
        }
        return {false, true};
    }

    if (confidence < publishThreshold_) {
        ++lowStreak_;
        if (lowStreak_ >= maxLowStreak_) {
            lost_ = true;
        }
        return {false, lost_};
    }

    lowStreak_ = 0;
    return {true, false};
}

std::array<uint8_t, 3> computeBgrChannelAverage(const NanoTrackImageView &image)
{
    if (image.empty()) {
        throw std::invalid_argument("计算通道均值需要非空图像。");
    }
    uint64_t sum0 = 0, sum1 = 0, sum2 = 0;
    const int w = image.width;
    const int h = image.height;
    for (int y = 0; y < h; ++y) {
        const uint8_t *row = image.data + static_cast<std::size_t>(y) * image.bytesPerLine;
        for (int x = 0; x < w; ++x) {
            sum0 += row[3 * x];
            sum1 += row[3 * x + 1];
            sum2 += row[3 * x + 2];
        }
    }
    const double count = double(w) * double(h);
    const uint8_t avg0 = static_cast<uint8_t>(double(sum0) / count);
    const uint8_t avg1 = static_cast<uint8_t>(double(sum1) / count);
    const uint8_t avg2 = static_cast<uint8_t>(double(sum2) / count);
    if (image.isBgr) {
        return {{avg0, avg1, avg2}};
    }
    return {{avg2, avg1, avg0}};
}

std::vector<float> extractNanoTrackSubwindowBgrNchw(const NanoTrackImageView &image,
                                                    double centerX,
                                                    double centerY,
                                                    int modelSize,
                                                    int originalSize,
                                                    const std::array<uint8_t, 3> &avgBgr)
{
    if (image.empty() || modelSize <= 0 || originalSize <= 0) {
        throw std::invalid_argument("NanoTrack 裁剪输入参数无效。");
    }

    const int sz = originalSize;
    const double c = (double(sz) + 1.0) * 0.5;
    const int xmin = static_cast<int>(std::floor(centerX - c + 0.5));
    const int ymin = static_cast<int>(std::floor(centerY - c + 0.5));
    const int xmax = xmin + sz - 1;
    const int ymax = ymin + sz - 1;

    std::vector<uint8_t> cropBgr(static_cast<std::size_t>(sz) * sz * 3U);
    for (std::size_t i = 0; i < static_cast<std::size_t>(sz) * sz; ++i) {
        cropBgr[i * 3U] = avgBgr[0];
        cropBgr[i * 3U + 1U] = avgBgr[1];
        cropBgr[i * 3U + 2U] = avgBgr[2];
    }

    const int x0 = std::max(0, xmin);
    const int y0 = std::max(0, ymin);
    const int x1 = std::min(image.width - 1, xmax);
    const int y1 = std::min(image.height - 1, ymax);

    if (x0 <= x1 && y0 <= y1) {
        const int dstX0 = x0 - xmin;
        const int dstY0 = y0 - ymin;
        const int copyW = x1 - x0 + 1;
        const int copyH = y1 - y0 + 1;
        if (image.isBgr) {
            for (int row = 0; row < copyH; ++row) {
                const uint8_t *src = image.data + static_cast<std::size_t>(y0 + row) * image.bytesPerLine +
                                     static_cast<std::size_t>(x0) * 3U;
                uint8_t *dst = cropBgr.data() +
                               (static_cast<std::size_t>(dstY0 + row) * sz + dstX0) * 3U;
                std::memcpy(dst, src, static_cast<std::size_t>(copyW) * 3U);
            }
        } else {
            for (int row = 0; row < copyH; ++row) {
                const uint8_t *src = image.data + static_cast<std::size_t>(y0 + row) * image.bytesPerLine +
                                     static_cast<std::size_t>(x0) * 3U;
                uint8_t *dst = cropBgr.data() +
                               (static_cast<std::size_t>(dstY0 + row) * sz + dstX0) * 3U;
                for (int col = 0; col < copyW; ++col) {
                    dst[3 * col] = src[3 * col + 2];
                    dst[3 * col + 1] = src[3 * col + 1];
                    dst[3 * col + 2] = src[3 * col];
                }
            }
        }
    }

    const std::size_t plane = static_cast<std::size_t>(modelSize) * modelSize;
    std::vector<float> nchw(plane * 3U);
    float *outB = nchw.data();
    float *outG = nchw.data() + plane;
    float *outR = nchw.data() + 2U * plane;

    if (sz == modelSize) {
        for (std::size_t i = 0; i < plane; ++i) {
            outB[i] = static_cast<float>(cropBgr[i * 3U]);
            outG[i] = static_cast<float>(cropBgr[i * 3U + 1U]);
            outR[i] = static_cast<float>(cropBgr[i * 3U + 2U]);
        }
        return nchw;
    }

    constexpr int kResizeBits = 11;
    constexpr int kResizeScale = 1 << kResizeBits;
    const double scale = double(sz) / double(modelSize);

    std::vector<int> x0Arr(static_cast<std::size_t>(modelSize));
    std::vector<int> x1Arr(static_cast<std::size_t>(modelSize));
    std::vector<int> ax0Arr(static_cast<std::size_t>(modelSize));
    std::vector<int> ax1Arr(static_cast<std::size_t>(modelSize));
    for (int ox = 0; ox < modelSize; ++ox) {
        double fx = (ox + 0.5) * scale - 0.5;
        int sx = static_cast<int>(std::floor(fx));
        fx -= sx;
        if (sx < 0) {
            fx = 0.0;
            sx = 0;
        }
        int sx1 = sx + 1;
        if (sx >= sz - 1) {
            fx = 0.0;
            sx = sz - 1;
            sx1 = sz - 1;
        }
        const int c1 = static_cast<int>(std::lrint(fx * kResizeScale));
        x0Arr[ox] = sx * 3;
        x1Arr[ox] = sx1 * 3;
        ax0Arr[ox] = kResizeScale - c1;
        ax1Arr[ox] = c1;
    }

    for (int oy = 0; oy < modelSize; ++oy) {
        double fy = (oy + 0.5) * scale - 0.5;
        int sy = static_cast<int>(std::floor(fy));
        fy -= sy;
        if (sy < 0) {
            fy = 0.0;
            sy = 0;
        }
        int sy1 = sy + 1;
        if (sy >= sz - 1) {
            fy = 0.0;
            sy = sz - 1;
            sy1 = sz - 1;
        }
        const int by1 = static_cast<int>(std::lrint(fy * kResizeScale));
        const int by0 = kResizeScale - by1;
        const uint8_t *row0 = cropBgr.data() + static_cast<std::size_t>(sy) * sz * 3U;
        const uint8_t *row1 = cropBgr.data() + static_cast<std::size_t>(sy1) * sz * 3U;
        const std::size_t rowOff = static_cast<std::size_t>(oy) * modelSize;

        for (int ox = 0; ox < modelSize; ++ox) {
            const int o0 = x0Arr[ox];
            const int o1 = x1Arr[ox];
            const int ax0 = ax0Arr[ox];
            const int ax1 = ax1Arr[ox];
            const int hb0 = (row0[o0] * ax0 + row0[o1] * ax1) >> 4;
            const int hb1 = (row1[o0] * ax0 + row1[o1] * ax1) >> 4;
            const int hg0 = (row0[o0 + 1] * ax0 + row0[o1 + 1] * ax1) >> 4;
            const int hg1 = (row1[o0 + 1] * ax0 + row1[o1 + 1] * ax1) >> 4;
            const int hr0 = (row0[o0 + 2] * ax0 + row0[o1 + 2] * ax1) >> 4;
            const int hr1 = (row1[o0 + 2] * ax0 + row1[o1 + 2] * ax1) >> 4;

            outB[rowOff + ox] = static_cast<float>(saturateCastU8((((by0 * hb0) >> 16) + ((by1 * hb1) >> 16) + 2) >> 2));
            outG[rowOff + ox] = static_cast<float>(saturateCastU8((((by0 * hg0) >> 16) + ((by1 * hg1) >> 16) + 2) >> 2));
            outR[rowOff + ox] = static_cast<float>(saturateCastU8((((by0 * hr0) >> 16) + ((by1 * hr1) >> 16) + 2) >> 2));
        }
    }

    return nchw;
}

NanoTrackTracker::NanoTrackTracker(NanoTrackInferenceEngine &engine, const NanoTrackConfig &config)
    : engine_(engine), config_(config)
{
    if (config_.outputSize != NanoTrackHeadOutput::kGrid) {
        throw std::invalid_argument("NanoTrack v2 要求 outputSize == 16。");
    }
    constexpr int S = NanoTrackHeadOutput::kGrid;

    std::array<double, S> hanning{};
    for (int i = 0; i < S; ++i) {
        hanning[i] = 0.5 - 0.5 * std::cos(2.0 * kPi * double(i) / double(S - 1));
    }
    const double ori = -double(S / 2) * double(config_.stride);
    for (int r = 0; r < S; ++r) {
        for (int c = 0; c < S; ++c) {
            const int idx = r * S + c;
            window_[idx] = hanning[r] * hanning[c];
            pointsX_[idx] = ori + double(config_.stride) * double(c);
            pointsY_[idx] = ori + double(config_.stride) * double(r);
        }
    }
}

void NanoTrackTracker::reset()
{
    initialized_ = false;
    hasLastTime_ = false;
    templateFeat_.clear();
    filterCx_.reset();
    filterCy_.reset();
    filterW_.reset();
    filterH_.reset();
}

void NanoTrackTracker::initialize(const NanoTrackImageView &frame, const NanoTrackBox &initialBox)
{
    if (frame.empty()) {
        throw std::invalid_argument("初始化画面为空。");
    }
    if (!std::isfinite(initialBox.x) || !std::isfinite(initialBox.y) ||
        !std::isfinite(initialBox.width) || !std::isfinite(initialBox.height) ||
        initialBox.width <= 0.0 || initialBox.height <= 0.0) {
        throw std::invalid_argument("初始目标框必须是有限且宽高大于 0 的框。");
    }

    reset();
    centerX_ = initialBox.x + (initialBox.width - 1.0) * 0.5;
    centerY_ = initialBox.y + (initialBox.height - 1.0) * 0.5;
    sizeW_ = initialBox.width;
    sizeH_ = initialBox.height;

    const double wZ = sizeW_ + config_.contextAmount * (sizeW_ + sizeH_);
    const double hZ = sizeH_ + config_.contextAmount * (sizeW_ + sizeH_);
    const int sZ = std::max(1, static_cast<int>(std::nearbyint(std::sqrt(wZ * hZ))));

    avgBgr_ = computeBgrChannelAverage(frame);
    const std::vector<float> zCrop = extractNanoTrackSubwindowBgrNchw(
        frame, centerX_, centerY_, config_.exemplarSize, sZ, avgBgr_);
    templateFeat_ = engine_.extractTemplate(zCrop);

    // Prime One-Euro filters at initial user box so frame 1 has zero startup jump.
    filterCx_.filter(centerX_, 0.0, config_.posMinCutoffHz, config_.posBeta, config_.derivCutoffHz);
    filterCy_.filter(centerY_, 0.0, config_.posMinCutoffHz, config_.posBeta, config_.derivCutoffHz);
    filterW_.filter(sizeW_, 0.0, config_.sizeMinCutoffHz, config_.sizeBeta, config_.derivCutoffHz);
    filterH_.filter(sizeH_, 0.0, config_.sizeMinCutoffHz, config_.sizeBeta, config_.derivCutoffHz);
    lastTrackTime_ = std::chrono::steady_clock::now();
    hasLastTime_ = true;
    initialized_ = true;
}

NanoTrackResult NanoTrackTracker::track(const NanoTrackImageView &frame, double overrideDtSec)
{
    if (!initialized_) {
        throw std::logic_error("NanoTrack 跟踪器尚未初始化，请先在画面上框选目标。");
    }
    if (frame.empty()) {
        throw std::invalid_argument("跟踪画面为空。");
    }

    const auto totalStart = std::chrono::steady_clock::now();
    double dtSec = overrideDtSec;
    if (dtSec <= 0.0) {
        if (hasLastTime_) {
            dtSec = std::chrono::duration<double>(totalStart - lastTrackTime_).count();
        } else {
            dtSec = 1.0 / 60.0;
        }
    }
    dtSec = std::max(0.005, std::min(dtSec, 0.25));
    lastTrackTime_ = totalStart;
    hasLastTime_ = true;

    const double wZ = sizeW_ + config_.contextAmount * (sizeW_ + sizeH_);
    const double hZ = sizeH_ + config_.contextAmount * (sizeW_ + sizeH_);
    const double sZ = std::sqrt(wZ * hZ);
    const double scaleZ = double(config_.exemplarSize) / sZ;
    const double sX = sZ * (double(config_.instanceSize) / double(config_.exemplarSize));
    const int sXRound = std::max(1, static_cast<int>(std::nearbyint(sX)));

    const std::vector<float> xCrop = extractNanoTrackSubwindowBgrNchw(
        frame, centerX_, centerY_, config_.instanceSize, sXRound, avgBgr_);
    const auto preprocessEnd = std::chrono::steady_clock::now();

    const std::vector<float> xFeat = engine_.extractSearch(xCrop);
    const NanoTrackHeadOutput head = engine_.runHead(templateFeat_, xFeat);
    const auto inferenceEnd = std::chrono::steady_clock::now();

    constexpr int S = NanoTrackHeadOutput::kGrid;
    constexpr int N = NanoTrackHeadOutput::kCells;
    const double refSz = contextSize(sizeW_ * scaleZ, sizeH_ * scaleZ);
    const double refAspect = sizeW_ / std::max(sizeH_, 1e-6);

    std::array<double, N> scores{};
    std::array<double, N> penalties{};
    std::array<double, N> pscores{};
    std::array<double, N> predCxArr{};
    std::array<double, N> predCyArr{};
    std::array<double, N> predWArr{};
    std::array<double, N> predHArr{};

    int bestIdx = 0;
    double bestPscore = -1.0;

    for (int i = 0; i < N; ++i) {
        const double c0 = double(head.cls[i]);
        const double c1 = double(head.cls[N + i]);
        const double m = std::max(c0, c1);
        const double e0 = std::exp(c0 - m);
        const double e1 = std::exp(c1 - m);
        const double score = e1 / (e0 + e1);

        const double x1 = pointsX_[i] - double(head.loc[i]);
        const double y1 = pointsY_[i] - double(head.loc[N + i]);
        const double x2 = pointsX_[i] + double(head.loc[2 * N + i]);
        const double y2 = pointsY_[i] + double(head.loc[3 * N + i]);
        const double cx = (x1 + x2) * 0.5;
        const double cy = (y1 + y2) * 0.5;
        const double bw = x2 - x1;
        const double bh = y2 - y1;

        double penalty = 0.0;
        if (bw > 1e-6 && bh > 1e-6 && refSz > 1e-6) {
            const double sc = changeRatio(contextSize(bw, bh) / refSz);
            const double rc = changeRatio(refAspect / (bw / bh));
            penalty = std::exp(-(rc * sc - 1.0) * config_.penaltyK);
        }
        const double pscore = penalty * score * (1.0 - config_.windowInfluence) +
                              window_[i] * config_.windowInfluence;

        scores[i] = score;
        penalties[i] = penalty;
        pscores[i] = pscore;
        predCxArr[i] = cx;
        predCyArr[i] = cy;
        predWArr[i] = bw;
        predHArr[i] = bh;

        if (i == 0 || pscore > bestPscore) {
            bestIdx = i;
            bestPscore = pscore;
        }
    }

    const double bestScore = scores[bestIdx];
    const double bestPenalty = penalties[bestIdx];

    // Layer 1: 3x3 peak-neighborhood soft-decode eliminates discrete 16x16 grid cell snapping with zero lag.
    double rawPredCx = predCxArr[bestIdx];
    double rawPredCy = predCyArr[bestIdx];
    double rawPredW = predWArr[bestIdx];
    double rawPredH = predHArr[bestIdx];
    if (config_.enableSubCellDecode) {
        const int br = bestIdx / S;
        const int bc = bestIdx % S;
        double sumW = 0.0;
        double accCx = 0.0, accCy = 0.0, accW = 0.0, accH = 0.0;
        for (int dr = -1; dr <= 1; ++dr) {
            const int r = br + dr;
            if (r < 0 || r >= S) continue;
            for (int dc = -1; dc <= 1; ++dc) {
                const int c = bc + dc;
                if (c < 0 || c >= S) continue;
                const int idx = r * S + c;
                if (pscores[idx] < bestPscore * 0.80 || scores[idx] < bestScore * 0.60) continue;
                const double w = std::exp((pscores[idx] - bestPscore) * 20.0);
                sumW += w;
                accCx += w * predCxArr[idx];
                accCy += w * predCyArr[idx];
                accW += w * predWArr[idx];
                accH += w * predHArr[idx];
            }
        }
        if (sumW > 1e-9) {
            rawPredCx = accCx / sumW;
            rawPredCy = accCy / sumW;
            rawPredW = accW / sumW;
            rawPredH = accH / sumW;
        }
    }

    const double dx = rawPredCx / scaleZ;
    const double dy = rawPredCy / scaleZ;
    const double predW = rawPredW / scaleZ;
    const double predH = rawPredH / scaleZ;

    // Layer 2: Internal crop center deadband prevents 1-px floor() oscillation on stationary targets,
    // while keeping full responsiveness on moving targets; scale only updates when confident.
    double nextCx = centerX_ + dx;
    double nextCy = centerY_ + dy;
    if (config_.internalCropDeadbandPx > 0.0 && std::hypot(dx, dy) < config_.internalCropDeadbandPx) {
        nextCx = centerX_ + dx * 0.25;
        nextCy = centerY_ + dy * 0.25;
    }

    double nextW = sizeW_;
    double nextH = sizeH_;
    if (bestScore >= config_.minSizeUpdateScore) {
        const double lr = bestPenalty * bestScore * config_.lr;
        nextW = sizeW_ * (1.0 - lr) + predW * lr;
        nextH = sizeH_ * (1.0 - lr) + predH * lr;
    }

    const double maxW = double(frame.width);
    const double maxH = double(frame.height);
    const double minW = std::min(10.0, maxW);
    const double minH = std::min(10.0, maxH);
    nextCx = std::max(0.0, std::min(nextCx, maxW));
    nextCy = std::max(0.0, std::min(nextCy, maxH));
    nextW = std::max(minW, std::min(nextW, maxW));
    nextH = std::max(minH, std::min(nextH, maxH));

    centerX_ = nextCx;
    centerY_ = nextCy;
    sizeW_ = nextW;
    sizeH_ = nextH;

    // Layer 3: Adaptive One-Euro filter on published box (statue-still at rest, zero lag on fast moves).
    double pubCx = centerX_;
    double pubCy = centerY_;
    double pubW = sizeW_;
    double pubH = sizeH_;
    if (config_.enableOneEuroFilter) {
        pubCx = filterCx_.filter(centerX_, dtSec, config_.posMinCutoffHz, config_.posBeta, config_.derivCutoffHz);
        pubCy = filterCy_.filter(centerY_, dtSec, config_.posMinCutoffHz, config_.posBeta, config_.derivCutoffHz);
        pubW = filterW_.filter(sizeW_, dtSec, config_.sizeMinCutoffHz, config_.sizeBeta, config_.derivCutoffHz);
        pubH = filterH_.filter(sizeH_, dtSec, config_.sizeMinCutoffHz, config_.sizeBeta, config_.derivCutoffHz);
        pubCx = std::max(0.0, std::min(pubCx, maxW));
        pubCy = std::max(0.0, std::min(pubCy, maxH));
        pubW = std::max(minW, std::min(pubW, maxW));
        pubH = std::max(minH, std::min(pubH, maxH));
    }

    const NanoTrackBox outBox{pubCx - pubW * 0.5, pubCy - pubH * 0.5, pubW, pubH};
    const auto totalEnd = std::chrono::steady_clock::now();

    const bool valid = std::isfinite(outBox.x) && std::isfinite(outBox.y) &&
                       std::isfinite(outBox.width) && std::isfinite(outBox.height) &&
                       outBox.width > 0.0 && outBox.height > 0.0 && std::isfinite(bestScore);

    return {
        outBox,
        static_cast<float>(bestScore),
        valid,
        std::chrono::duration<double, std::milli>(preprocessEnd - totalStart).count(),
        std::chrono::duration<double, std::milli>(inferenceEnd - preprocessEnd).count(),
        std::chrono::duration<double, std::milli>(totalEnd - totalStart).count()
    };
}
