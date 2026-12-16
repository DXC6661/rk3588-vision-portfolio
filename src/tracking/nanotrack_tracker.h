#pragma once

#include "nanotrack_inference_engine.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <vector>

struct NanoTrackImageView {
    const uint8_t *data = nullptr;
    int width = 0;
    int height = 0;
    int bytesPerLine = 0;
    bool isBgr = false;

    bool empty() const
    {
        return data == nullptr || width <= 0 || height <= 0 || bytesPerLine < width * 3;
    }
};

struct NanoTrackBox {
    double x = 0.0;
    double y = 0.0;
    double width = 0.0;
    double height = 0.0;
};

struct NanoTrackConfig {
    // Base NanoTrack v2 configv2.yaml geometry & scoring parameters.
    int exemplarSize = NanoTrackInferenceEngine::kExemplarSize;
    int instanceSize = NanoTrackInferenceEngine::kInstanceSize;
    int outputSize = NanoTrackHeadOutput::kGrid;
    int stride = 16;
    double contextAmount = 0.5;
    double windowInfluence = 0.490;
    double penaltyK = 0.150;
    // 60-FPS tuned scale learning rate (reduces crop breathing vs 25-FPS 0.385).
    double lr = 0.12;

    // Anti-jitter controls (sub-cell soft-decode + adaptive One-Euro filter).
    bool enableSubCellDecode = true;
    bool enableOneEuroFilter = true;
    double posMinCutoffHz = 1.6;   // Low cutoff when stationary -> dead-steady box
    double posBeta = 0.04;         // High speed slope -> zero lag on fast motion
    double sizeMinCutoffHz = 0.5;  // Very steady box width/height -> zero breathing
    double sizeBeta = 0.005;
    double derivCutoffHz = 1.0;
    double internalCropDeadbandPx = 1.2; // Prevents 1-px crop floor() flip on still target
    double minSizeUpdateScore = 0.55;    // Freeze scale update during low-confidence dips

    static NanoTrackConfig fromEnvironment();
    static NanoTrackConfig rawReference(); // Exact upstream configv2.yaml without smoothing
};

struct NanoTrackResult {
    NanoTrackBox box;
    float confidence = 0.0F;
    bool valid = false;
    double preprocessMilliseconds = 0.0;
    double inferenceMilliseconds = 0.0;
    double totalMilliseconds = 0.0;
};

struct NanoTrackLossDecision {
    bool publishBox = false;
    bool lost = false;
};

class NanoTrackLossPolicy {
public:
    NanoTrackLossPolicy(float publishThreshold = 0.45F,
                        float recoverThreshold = 0.55F,
                        int maxLowStreak = 45);

    void reset();
    NanoTrackLossDecision observe(bool valid, float confidence);
    bool lost() const { return lost_; }

private:
    float publishThreshold_;
    float recoverThreshold_;
    int maxLowStreak_;
    int lowStreak_ = 0;
    bool lost_ = false;
};

// Adaptive One-Euro low-pass filter (Casiez et al.): steady at rest, zero lag on fast motion.
class OneEuroFilter1D {
public:
    void reset();
    double filter(double value, double dtSec, double minCutoffHz, double beta, double derivCutoffHz);

private:
    bool initialized_ = false;
    double xPrev_ = 0.0;
    double dxPrev_ = 0.0;
};

std::array<uint8_t, 3> computeBgrChannelAverage(const NanoTrackImageView &image);

std::vector<float> extractNanoTrackSubwindowBgrNchw(const NanoTrackImageView &image,
                                                    double centerX,
                                                    double centerY,
                                                    int modelSize,
                                                    int originalSize,
                                                    const std::array<uint8_t, 3> &avgBgr);

class NanoTrackTracker {
public:
    explicit NanoTrackTracker(NanoTrackInferenceEngine &engine,
                              const NanoTrackConfig &config = NanoTrackConfig());

    void initialize(const NanoTrackImageView &frame, const NanoTrackBox &initialBox);
    NanoTrackResult track(const NanoTrackImageView &frame, double overrideDtSec = -1.0);
    void reset();

    bool initialized() const { return initialized_; }
    const NanoTrackConfig &config() const { return config_; }

private:
    NanoTrackInferenceEngine &engine_;
    NanoTrackConfig config_;
    std::array<double, NanoTrackHeadOutput::kCells> window_{};
    std::array<double, NanoTrackHeadOutput::kCells> pointsX_{};
    std::array<double, NanoTrackHeadOutput::kCells> pointsY_{};

    bool initialized_ = false;
    double centerX_ = 0.0;
    double centerY_ = 0.0;
    double sizeW_ = 0.0;
    double sizeH_ = 0.0;
    std::array<uint8_t, 3> avgBgr_{{0, 0, 0}};
    std::vector<float> templateFeat_;

    bool hasLastTime_ = false;
    std::chrono::steady_clock::time_point lastTrackTime_{};
    OneEuroFilter1D filterCx_;
    OneEuroFilter1D filterCy_;
    OneEuroFilter1D filterW_;
    OneEuroFilter1D filterH_;
};
