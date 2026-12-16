#pragma once

#include <array>
#include <vector>

struct NanoTrackHeadOutput {
    static constexpr int kGrid = 16;
    static constexpr int kCells = kGrid * kGrid;

    // Raw classification logits [1, 2, 16, 16] (channel 0 = background, channel 1 = foreground).
    std::array<float, 2 * kCells> cls{};
    // Anchor-free box deltas [1, 4, 16, 16] (dx1, dy1, dx2, dy2 relative to grid points).
    std::array<float, 4 * kCells> loc{};
};

class NanoTrackInferenceEngine {
public:
    virtual ~NanoTrackInferenceEngine() = default;

    static constexpr int kExemplarSize = 127;
    static constexpr int kInstanceSize = 255;
    static constexpr int kFeatureChannels = 48;
    static constexpr int kTemplateFeatSide = 8;
    static constexpr int kSearchFeatSide = 16;
    static constexpr int kTemplateFeatElems = kFeatureChannels * kTemplateFeatSide * kTemplateFeatSide; // 3072
    static constexpr int kSearchFeatElems = kFeatureChannels * kSearchFeatSide * kSearchFeatSide;       // 12288

    // Runs nanotrack_v2_backbone_127: BGR float32 [0..255] NCHW [1,3,127,127] -> [1,48,8,8].
    virtual std::vector<float> extractTemplate(const std::vector<float> &templateBgrNchw) = 0;

    // Runs nanotrack_v2_backbone_255: BGR float32 [0..255] NCHW [1,3,255,255] -> [1,48,16,16].
    virtual std::vector<float> extractSearch(const std::vector<float> &searchBgrNchw) = 0;

    // Runs nanotrack_v2_head: (zFeat [1,48,8,8], xFeat [1,48,16,16]) -> (cls [1,2,16,16], loc [1,4,16,16]).
    virtual NanoTrackHeadOutput runHead(const std::vector<float> &zFeat,
                                        const std::vector<float> &xFeat) = 0;
};
