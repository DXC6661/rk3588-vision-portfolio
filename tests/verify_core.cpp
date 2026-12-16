// Standalone zero-Qt, zero-OpenCV C++14 verification of the production tracking core:
// compiles directly against src/tracking/nanotrack_tracker.cpp (no mock copies).
// Build (Linux/macOS): g++ -std=c++14 -O2 -Isrc/tracking tests/verify_core.cpp src/tracking/nanotrack_tracker.cpp -o verify_core && ./verify_core
// Build (Windows MSVC): cl /EHsc /O2 /utf-8 /Isrc/tracking tests/verify_core.cpp src/tracking/nanotrack_tracker.cpp /Fe:verify_core.exe && verify_core.exe

#include "nanotrack_tracker.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <stdexcept>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { std::printf("[FAIL] line %d: %s\n", __LINE__, #expr); return __LINE__; } } while (0)

namespace {

struct DeterministicMockEngine : NanoTrackInferenceEngine {
    int initCalls = 0, searchCalls = 0, headCalls = 0;
    double jitterAmp = 0.0;
    int step = 0;

    std::vector<float> extractTemplate(const std::vector<float> &t) override {
        ++initCalls;
        if (t.size() != 3U * 127U * 127U) throw std::runtime_error("unexpected template size");
        return std::vector<float>(kTemplateFeatElems, 0.25F);
    }

    std::vector<float> extractSearch(const std::vector<float> &s) override {
        ++searchCalls;
        if (s.size() != 3U * 255U * 255U) throw std::runtime_error("unexpected search size");
        return std::vector<float>(kSearchFeatElems, 0.25F);
    }

    NanoTrackHeadOutput runHead(const std::vector<float> &z, const std::vector<float> &x) override {
        ++headCalls;
        ++step;
        if (z.size() != kTemplateFeatElems || x.size() != kSearchFeatElems)
            throw std::runtime_error("unexpected feature size");
        NanoTrackHeadOutput out;
        constexpr int N = NanoTrackHeadOutput::kCells;
        out.cls.fill(0.0F);
        out.loc.fill(32.0F);

        // Simulate two adjacent cells competing on a 16x16 grid boundary: (8,8) and (8,7)
        const int cA = 8 * 16 + 8; // point = (0, 0)
        const int cB = 8 * 16 + 7; // point = (-16, 0)
        const float eps = (step % 2 == 0) ? 0.01F : -0.01F;
        out.cls[cA] = -3.0F; out.cls[N + cA] = 3.0F + eps;
        out.cls[cB] = -3.0F; out.cls[N + cB] = 3.0F - eps;

        // Cell A predicts dx = +jitterAmp, Cell B predicts dx = -jitterAmp (relative to cell point)
        const float halfW = 32.0F + static_cast<float>((step % 2 == 0 ? 1.0 : -1.0) * jitterAmp * 0.5);
        out.loc[cA] = halfW - static_cast<float>(jitterAmp);
        out.loc[2 * N + cA] = halfW + static_cast<float>(jitterAmp);
        out.loc[cB] = halfW + 16.0F + static_cast<float>(jitterAmp);
        out.loc[2 * N + cB] = halfW - 16.0F - static_cast<float>(jitterAmp);
        return out;
    }
};

} // namespace

int main()
{
    // 1. Verify zero-OpenCV BGR channel average & 11-bit fixed-point bilinear resize + avg-padding
    const int W = 320, H = 180;
    std::vector<uint8_t> rgb(static_cast<std::size_t>(W) * H * 3U);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const std::size_t idx = (static_cast<std::size_t>(y) * W + x) * 3U;
            rgb[idx] = 80;      // R
            rgb[idx + 1] = 140; // G
            rgb[idx + 2] = 210; // B
        }
    }
    NanoTrackImageView view{rgb.data(), W, H, W * 3, false};
    const auto avg = computeBgrChannelAverage(view);
    CHECK(avg[0] == 210 && avg[1] == 140 && avg[2] == 80);

    const auto patch = extractNanoTrackSubwindowBgrNchw(view, 0.0, 0.0, 127, 90, avg);
    CHECK(patch.size() == 3U * 127U * 127U);
    const std::size_t plane = 127U * 127U;
    CHECK(std::abs(patch[0] - 210.0F) < 1.0F);
    CHECK(std::abs(patch[plane] - 140.0F) < 1.0F);
    CHECK(std::abs(patch[2U * plane] - 80.0F) < 1.0F);
    std::printf("[PASS] 1. Zero-OpenCV RGB->BGR avg-pad crop & 11-bit bilinear resize\n");

    // 2. Verify 3-layer anti-jitter (3x3 sub-cell soft-decode + LR=0.12 + One-Euro) vs raw decode
    DeterministicMockEngine rawEng, smoothEng;
    rawEng.jitterAmp = 6.0;
    smoothEng.jitterAmp = 6.0;
    NanoTrackTracker rawTracker(rawEng, NanoTrackConfig::rawReference());
    NanoTrackTracker smoothTracker(smoothEng, NanoTrackConfig());
    rawTracker.initialize(view, {120.0, 60.0, 64.0, 64.0});
    smoothTracker.initialize(view, {120.0, 60.0, 64.0, 64.0});
    CHECK(rawEng.initCalls == 1 && smoothEng.initCalls == 1);

    double rawDeltaSum = 0.0, smoothDeltaSum = 0.0;
    double prevRawCx = 152.0, prevSmoothCx = 152.0;
    for (int i = 0; i < 60; ++i) {
        const auto rr = rawTracker.track(view, 1.0 / 60.0);
        const auto sr = smoothTracker.track(view, 1.0 / 60.0);
        const double rcx = rr.box.x + rr.box.width * 0.5;
        const double scx = sr.box.x + sr.box.width * 0.5;
        if (i >= 10) {
            rawDeltaSum += std::abs(rcx - prevRawCx);
            smoothDeltaSum += std::abs(scx - prevSmoothCx);
        }
        prevRawCx = rcx;
        prevSmoothCx = scx;
    }
    const double rawMeanJump = rawDeltaSum / 50.0;
    const double smoothMeanJump = smoothDeltaSum / 50.0;
    CHECK(smoothMeanJump < rawMeanJump * 0.25);
    std::printf("[PASS] 2. Sub-cell soft-decode + One-Euro jitter cut: %.3f px -> %.3f px (%.1fx lower)\n",
                rawMeanJump, smoothMeanJump, rawMeanJump / std::max(smoothMeanJump, 1e-6));

    // 3. Verify One-Euro filter opens up with minimal lag on rapid target motion (900 px/s)
    OneEuroFilter1D oe;
    oe.filter(100.0, 0.0, 1.6, 0.04, 1.0);
    double target = 100.0, filtered = 100.0;
    for (int i = 0; i < 20; ++i) {
        target += 15.0; // 900 px/s at 60 Hz
        filtered = oe.filter(target, 1.0 / 60.0, 1.6, 0.04, 1.0);
    }
    CHECK(std::abs(target - filtered) < 8.0);
    std::printf("[PASS] 3. One-Euro adaptive bandwidth fast-motion lag: %.2f px at 900 px/s\n",
                std::abs(target - filtered));

    // 4. Verify confidence hysteresis loss policy
    NanoTrackLossPolicy loss(0.45F, 0.55F, 5);
    CHECK(loss.observe(true, 0.92F).publishBox && !loss.lost());
    for (int i = 0; i < 4; ++i) CHECK(!loss.observe(true, 0.30F).publishBox && !loss.lost());
    CHECK(loss.observe(true, 0.30F).lost);
    CHECK(!loss.observe(true, 0.50F).publishBox); // hysteresis prevents flicker
    CHECK(loss.observe(true, 0.60F).publishBox && !loss.lost());
    std::printf("[PASS] 4. Confidence hysteresis loss policy (0.45 pause / 0.55 recover)\n");

    std::printf("ALL CORE TRACKING VERIFICATIONS PASSED (4/4)\n");
    return 0;
}
