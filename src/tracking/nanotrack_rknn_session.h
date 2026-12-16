#pragma once

#include "nanotrack_inference_engine.h"

#include <memory>
#include <string>

class NanoTrackRknnSession : public NanoTrackInferenceEngine {
public:
    NanoTrackRknnSession(const std::string &backbone127Path,
                         const std::string &backbone255Path,
                         const std::string &headPath,
                         const std::string &coreMaskOverride = "");
    ~NanoTrackRknnSession() override;

    NanoTrackRknnSession(const NanoTrackRknnSession &) = delete;
    NanoTrackRknnSession &operator=(const NanoTrackRknnSession &) = delete;

    std::vector<float> extractTemplate(const std::vector<float> &templateBgrNchw) override;
    std::vector<float> extractSearch(const std::vector<float> &searchBgrNchw) override;
    NanoTrackHeadOutput runHead(const std::vector<float> &zFeat,
                                const std::vector<float> &xFeat) override;

    std::string coreMaskName() const;
    static bool isAvailable();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
