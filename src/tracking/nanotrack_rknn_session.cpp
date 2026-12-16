#include "nanotrack_rknn_session.h"

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

#ifdef MHF_HAS_RKNN
#include <rknn_api.h>
#endif

namespace {

#ifdef MHF_HAS_RKNN
std::vector<uint8_t> readBinaryFile(const std::string &path)
{
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        throw std::runtime_error("无法打开 NanoTrack RKNN 模型：" + path);
    }
    const std::streamoff size = ifs.tellg();
    if (size <= 0) {
        throw std::runtime_error("NanoTrack RKNN 模型文件为空：" + path);
    }
    ifs.seekg(0, std::ios::beg);
    std::vector<uint8_t> data(static_cast<std::size_t>(size));
    if (!ifs.read(reinterpret_cast<char *>(data.data()), size)) {
        throw std::runtime_error("读取 NanoTrack RKNN 模型文件失败：" + path);
    }
    return data;
}

void nchwToNhwc4D(const std::vector<float> &src, int c, int h, int w, std::vector<float> &dst)
{
    const std::size_t hw = static_cast<std::size_t>(h) * w;
    dst.resize(static_cast<std::size_t>(c) * hw);
    for (std::size_t i = 0; i < hw; ++i) {
        float *out = dst.data() + i * static_cast<std::size_t>(c);
        for (int ch = 0; ch < c; ++ch) {
            out[ch] = src[static_cast<std::size_t>(ch) * hw + i];
        }
    }
}

void copyOutputAsNchw4D(const float *src,
                        const rknn_tensor_attr &attr,
                        int c,
                        int h,
                        int w,
                        float *dst)
{
    const std::size_t hw = static_cast<std::size_t>(h) * w;
    if (attr.n_dims == 4 && attr.fmt == RKNN_TENSOR_NHWC && int(attr.dims[3]) == c) {
        for (std::size_t i = 0; i < hw; ++i) {
            const float *in = src + i * static_cast<std::size_t>(c);
            for (int ch = 0; ch < c; ++ch) {
                dst[static_cast<std::size_t>(ch) * hw + i] = in[ch];
            }
        }
    } else {
        std::memcpy(dst, src, static_cast<std::size_t>(c) * hw * sizeof(float));
    }
}

const char *fmtName(rknn_tensor_format fmt)
{
    switch (fmt) {
    case RKNN_TENSOR_NCHW: return "NCHW";
    case RKNN_TENSOR_NHWC: return "NHWC";
    case RKNN_TENSOR_NC1HWC2: return "NC1HWC2";
    default: return "UNDEF";
    }
}

void logTensorAttr(const char *tag, const rknn_tensor_attr &a)
{
    std::cerr << "  " << tag << "[" << a.index << "] name=" << a.name << " dims=[";
    for (uint32_t d = 0; d < a.n_dims; ++d) {
        if (d > 0) std::cerr << ",";
        std::cerr << a.dims[d];
    }
    std::cerr << "] n_elems=" << a.n_elems << " fmt=" << fmtName(a.fmt) << std::endl;
}

std::pair<rknn_core_mask, std::string> resolveCoreMask(const std::string &overrideStr)
{
    std::string spec = overrideStr;
    if (spec.empty()) {
        if (const char *env = std::getenv("MHF_RKNN_CORE_MASK")) {
            spec = env;
        }
    }
    if (spec == "auto") return {RKNN_NPU_CORE_AUTO, "auto"};
    if (spec == "0") return {RKNN_NPU_CORE_0, "0"};
    if (spec == "1") return {RKNN_NPU_CORE_1, "1"};
    if (spec == "2") return {RKNN_NPU_CORE_2, "2"};
    if (spec == "01") return {RKNN_NPU_CORE_0_1, "01"};
    if (spec == "012") return {RKNN_NPU_CORE_0_1_2, "012"};
    // Single NPU core is optimal for 1 MB MobileNetV3 NanoTrack v2 (avoids multi-core sync latency).
    return {RKNN_NPU_CORE_0, "0"};
}

void bindTensor4D(rknn_input &in,
                  uint32_t index,
                  const rknn_tensor_attr &attr,
                  const std::vector<float> &nchw,
                  int c,
                  int h,
                  int w,
                  std::vector<float> &scratch)
{
    in.index = index;
    in.type = RKNN_TENSOR_FLOAT32;
    in.pass_through = 0;
    if (attr.n_dims == 4 && attr.fmt == RKNN_TENSOR_NHWC) {
        nchwToNhwc4D(nchw, c, h, w, scratch);
        in.fmt = RKNN_TENSOR_NHWC;
        in.buf = scratch.data();
        in.size = static_cast<uint32_t>(scratch.size() * sizeof(float));
    } else {
        in.fmt = RKNN_TENSOR_NCHW;
        in.buf = const_cast<float *>(nchw.data());
        in.size = static_cast<uint32_t>(nchw.size() * sizeof(float));
    }
}
#endif

} // namespace

#ifdef MHF_HAS_RKNN

class NanoTrackRknnSession::Impl {
public:
    Impl(const std::string &b127Path,
         const std::string &b255Path,
         const std::string &headPath,
         const std::string &coreMaskOverride)
    {
        try {
            load(b127Path, b255Path, headPath, coreMaskOverride);
        } catch (...) {
            release();
            throw;
        }
    }

    ~Impl() { release(); }

    void initSingleBackbone(const std::string &path,
                            const char *label,
                            rknn_core_mask mask,
                            uint32_t expectedInElems,
                            uint32_t expectedOutElems,
                            rknn_context &ctx,
                            bool &loaded,
                            rknn_tensor_attr &inAttr,
                            rknn_tensor_attr &outAttr)
    {
        std::vector<uint8_t> buf = readBinaryFile(path);
        int ret = rknn_init(&ctx, buf.data(), static_cast<uint32_t>(buf.size()), 0, nullptr);
        if (ret < 0) {
            std::ostringstream oss;
            oss << "NanoTrack " << label << " rknn_init 失败（ret=" << ret << "）：" << path;
            throw std::runtime_error(oss.str());
        }
        loaded = true;
        rknn_set_core_mask(ctx, mask);

        rknn_input_output_num io{};
        ret = rknn_query(ctx, RKNN_QUERY_IN_OUT_NUM, &io, sizeof(io));
        if (ret < 0 || io.n_input != 1 || io.n_output != 1) {
            throw std::runtime_error(std::string("NanoTrack ") + label + " 接口数量不符（期望 1 输入 1 输出）。");
        }
        std::memset(&inAttr, 0, sizeof(inAttr));
        inAttr.index = 0;
        if (rknn_query(ctx, RKNN_QUERY_INPUT_ATTR, &inAttr, sizeof(inAttr)) < 0) {
            throw std::runtime_error(std::string("查询 NanoTrack ") + label + " 输入属性失败。");
        }
        std::memset(&outAttr, 0, sizeof(outAttr));
        outAttr.index = 0;
        if (rknn_query(ctx, RKNN_QUERY_OUTPUT_ATTR, &outAttr, sizeof(outAttr)) < 0) {
            throw std::runtime_error(std::string("查询 NanoTrack ") + label + " 输出属性失败。");
        }
        if (inAttr.n_elems != expectedInElems || outAttr.n_elems != expectedOutElems) {
            std::ostringstream oss;
            oss << "NanoTrack " << label << " 张量维度不符（in=" << inAttr.n_elems
                << " out=" << outAttr.n_elems << "）。";
            throw std::runtime_error(oss.str());
        }
        std::cerr << "[NanoTrack RKNN] Loaded " << label << ": " << path << " (core=" << maskName << ")" << std::endl;
        logTensorAttr("in", inAttr);
        logTensorAttr("out", outAttr);
    }

    void load(const std::string &b127Path,
              const std::string &b255Path,
              const std::string &headPath,
              const std::string &coreMaskOverride)
    {
        const auto maskChoice = resolveCoreMask(coreMaskOverride);
        maskName = maskChoice.second;

        initSingleBackbone(
            b127Path, "backbone_127", maskChoice.first,
            3U * 127U * 127U, NanoTrackInferenceEngine::kTemplateFeatElems,
            b127Ctx, b127Loaded, b127InAttr, b127OutAttr);

        initSingleBackbone(
            b255Path, "backbone_255", maskChoice.first,
            3U * 255U * 255U, NanoTrackInferenceEngine::kSearchFeatElems,
            b255Ctx, b255Loaded, b255InAttr, b255OutAttr);

        // Load head: input1 [1,48,8,8] + input2 [1,48,16,16] -> output1 [1,2,16,16] + output2 [1,4,16,16]
        std::vector<uint8_t> buf = readBinaryFile(headPath);
        int ret = rknn_init(&headCtx, buf.data(), static_cast<uint32_t>(buf.size()), 0, nullptr);
        if (ret < 0) {
            std::ostringstream oss;
            oss << "NanoTrack head rknn_init 失败（ret=" << ret << "）：" << headPath;
            throw std::runtime_error(oss.str());
        }
        headLoaded = true;
        rknn_set_core_mask(headCtx, maskChoice.first);

        rknn_input_output_num io{};
        ret = rknn_query(headCtx, RKNN_QUERY_IN_OUT_NUM, &io, sizeof(io));
        if (ret < 0 || io.n_input != 2 || io.n_output != 2) {
            throw std::runtime_error("NanoTrack head 接口数量不符（期望 2 输入 2 输出）。");
        }
        std::cerr << "[NanoTrack RKNN] Loaded head: " << headPath << " (core=" << maskName << ")" << std::endl;
        for (uint32_t i = 0; i < 2; ++i) {
            std::memset(&headInAttrs[i], 0, sizeof(rknn_tensor_attr));
            headInAttrs[i].index = i;
            if (rknn_query(headCtx, RKNN_QUERY_INPUT_ATTR, &headInAttrs[i], sizeof(rknn_tensor_attr)) < 0) {
                throw std::runtime_error("查询 NanoTrack head 输入属性失败。");
            }
            logTensorAttr("head_in", headInAttrs[i]);
        }
        if (headInAttrs[0].n_elems == NanoTrackInferenceEngine::kTemplateFeatElems &&
            headInAttrs[1].n_elems == NanoTrackInferenceEngine::kSearchFeatElems) {
            headZIdx = 0; headXIdx = 1;
        } else if (headInAttrs[1].n_elems == NanoTrackInferenceEngine::kTemplateFeatElems &&
                   headInAttrs[0].n_elems == NanoTrackInferenceEngine::kSearchFeatElems) {
            headZIdx = 1; headXIdx = 0;
        } else {
            throw std::runtime_error("NanoTrack head 输入特征尺寸不符（期望 48x8x8 与 48x16x16）。");
        }

        for (uint32_t i = 0; i < 2; ++i) {
            std::memset(&headOutAttrs[i], 0, sizeof(rknn_tensor_attr));
            headOutAttrs[i].index = i;
            if (rknn_query(headCtx, RKNN_QUERY_OUTPUT_ATTR, &headOutAttrs[i], sizeof(rknn_tensor_attr)) < 0) {
                throw std::runtime_error("查询 NanoTrack head 输出属性失败。");
            }
            logTensorAttr("head_out", headOutAttrs[i]);
        }
        if (headOutAttrs[0].n_elems == 2U * NanoTrackHeadOutput::kCells &&
            headOutAttrs[1].n_elems == 4U * NanoTrackHeadOutput::kCells) {
            headClsIdx = 0; headLocIdx = 1;
        } else if (headOutAttrs[1].n_elems == 2U * NanoTrackHeadOutput::kCells &&
                   headOutAttrs[0].n_elems == 4U * NanoTrackHeadOutput::kCells) {
            headClsIdx = 1; headLocIdx = 0;
        } else {
            throw std::runtime_error("NanoTrack head 输出尺寸不符（期望 cls=2x16x16 与 loc=4x16x16）。");
        }
    }

    std::vector<float> extractTemplate(const std::vector<float> &templateBgrNchw)
    {
        if (templateBgrNchw.size() != 3U * 127U * 127U) {
            throw std::invalid_argument("NanoTrack template 输入尺寸不符。");
        }
        rknn_input in{};
        bindTensor4D(in, 0, b127InAttr, templateBgrNchw, 3, 127, 127, scratch127);
        int ret = rknn_inputs_set(b127Ctx, 1, &in);
        if (ret < 0) throw std::runtime_error("NanoTrack backbone_127 inputs_set 失败。");
        ret = rknn_run(b127Ctx, nullptr);
        if (ret < 0) throw std::runtime_error("NanoTrack backbone_127 rknn_run 失败。");

        rknn_output out{};
        out.index = 0;
        out.want_float = 1;
        out.is_prealloc = 0;
        ret = rknn_outputs_get(b127Ctx, 1, &out, nullptr);
        if (ret < 0) throw std::runtime_error("NanoTrack backbone_127 outputs_get 失败。");
        struct Guard { rknn_context c; rknn_output *o; ~Guard() { rknn_outputs_release(c, 1, o); } } g{b127Ctx, &out};

        std::vector<float> zFeat(NanoTrackInferenceEngine::kTemplateFeatElems);
        copyOutputAsNchw4D(static_cast<const float *>(out.buf), b127OutAttr, 48, 8, 8, zFeat.data());
        return zFeat;
    }

    std::vector<float> extractSearch(const std::vector<float> &searchBgrNchw)
    {
        if (searchBgrNchw.size() != 3U * 255U * 255U) {
            throw std::invalid_argument("NanoTrack search 输入尺寸不符。");
        }
        rknn_input in{};
        bindTensor4D(in, 0, b255InAttr, searchBgrNchw, 3, 255, 255, scratch255);
        int ret = rknn_inputs_set(b255Ctx, 1, &in);
        if (ret < 0) throw std::runtime_error("NanoTrack backbone_255 inputs_set 失败。");
        ret = rknn_run(b255Ctx, nullptr);
        if (ret < 0) throw std::runtime_error("NanoTrack backbone_255 rknn_run 失败。");

        rknn_output out{};
        out.index = 0;
        out.want_float = 1;
        out.is_prealloc = 0;
        ret = rknn_outputs_get(b255Ctx, 1, &out, nullptr);
        if (ret < 0) throw std::runtime_error("NanoTrack backbone_255 outputs_get 失败。");
        struct Guard { rknn_context c; rknn_output *o; ~Guard() { rknn_outputs_release(c, 1, o); } } g{b255Ctx, &out};

        std::vector<float> xFeat(NanoTrackInferenceEngine::kSearchFeatElems);
        copyOutputAsNchw4D(static_cast<const float *>(out.buf), b255OutAttr, 48, 16, 16, xFeat.data());
        return xFeat;
    }

    NanoTrackHeadOutput runHead(const std::vector<float> &zFeat,
                                const std::vector<float> &xFeat)
    {
        if (zFeat.size() != NanoTrackInferenceEngine::kTemplateFeatElems ||
            xFeat.size() != NanoTrackInferenceEngine::kSearchFeatElems) {
            throw std::invalid_argument("NanoTrack head 输入特征长度不符。");
        }
        rknn_input inputs[2];
        std::memset(inputs, 0, sizeof(inputs));
        bindTensor4D(inputs[headZIdx], static_cast<uint32_t>(headZIdx), headInAttrs[headZIdx], zFeat, 48, 8, 8, scratchHeadZ);
        bindTensor4D(inputs[headXIdx], static_cast<uint32_t>(headXIdx), headInAttrs[headXIdx], xFeat, 48, 16, 16, scratchHeadX);

        int ret = rknn_inputs_set(headCtx, 2, inputs);
        if (ret < 0) throw std::runtime_error("NanoTrack head inputs_set 失败。");
        ret = rknn_run(headCtx, nullptr);
        if (ret < 0) throw std::runtime_error("NanoTrack head rknn_run 失败。");

        rknn_output outputs[2];
        std::memset(outputs, 0, sizeof(outputs));
        for (uint32_t i = 0; i < 2; ++i) {
            outputs[i].index = i;
            outputs[i].want_float = 1;
            outputs[i].is_prealloc = 0;
        }
        ret = rknn_outputs_get(headCtx, 2, outputs, nullptr);
        if (ret < 0) throw std::runtime_error("NanoTrack head outputs_get 失败。");
        struct Guard { rknn_context c; rknn_output *o; ~Guard() { rknn_outputs_release(c, 2, o); } } g{headCtx, outputs};

        NanoTrackHeadOutput head;
        copyOutputAsNchw4D(static_cast<const float *>(outputs[headClsIdx].buf),
                           headOutAttrs[headClsIdx], 2, 16, 16, head.cls.data());
        copyOutputAsNchw4D(static_cast<const float *>(outputs[headLocIdx].buf),
                           headOutAttrs[headLocIdx], 4, 16, 16, head.loc.data());
        return head;
    }

    void release()
    {
        if (headLoaded) { rknn_destroy(headCtx); headCtx = 0; headLoaded = false; }
        if (b255Loaded) { rknn_destroy(b255Ctx); b255Ctx = 0; b255Loaded = false; }
        if (b127Loaded) { rknn_destroy(b127Ctx); b127Ctx = 0; b127Loaded = false; }
    }

    std::string maskName = "0";
    rknn_context b127Ctx = 0, b255Ctx = 0, headCtx = 0;
    bool b127Loaded = false, b255Loaded = false, headLoaded = false;
    rknn_tensor_attr b127InAttr{}, b127OutAttr{};
    rknn_tensor_attr b255InAttr{}, b255OutAttr{};
    rknn_tensor_attr headInAttrs[2]{}, headOutAttrs[2]{};
    int headZIdx = 0, headXIdx = 1, headClsIdx = 0, headLocIdx = 1;
    std::vector<float> scratch127, scratch255, scratchHeadZ, scratchHeadX;
};

NanoTrackRknnSession::NanoTrackRknnSession(const std::string &backbone127Path,
                                           const std::string &backbone255Path,
                                           const std::string &headPath,
                                           const std::string &coreMaskOverride)
    : impl_(new Impl(backbone127Path, backbone255Path, headPath, coreMaskOverride))
{
}

NanoTrackRknnSession::~NanoTrackRknnSession() = default;

std::vector<float> NanoTrackRknnSession::extractTemplate(const std::vector<float> &templateBgrNchw)
{
    return impl_->extractTemplate(templateBgrNchw);
}

std::vector<float> NanoTrackRknnSession::extractSearch(const std::vector<float> &searchBgrNchw)
{
    return impl_->extractSearch(searchBgrNchw);
}

NanoTrackHeadOutput NanoTrackRknnSession::runHead(const std::vector<float> &zFeat,
                                                  const std::vector<float> &xFeat)
{
    return impl_->runHead(zFeat, xFeat);
}

std::string NanoTrackRknnSession::coreMaskName() const { return impl_->maskName; }
bool NanoTrackRknnSession::isAvailable() { return true; }

#else

class NanoTrackRknnSession::Impl {};

NanoTrackRknnSession::NanoTrackRknnSession(const std::string &,
                                           const std::string &,
                                           const std::string &,
                                           const std::string &)
{
    throw std::runtime_error("当前构建未链接 RK3588 librknnrt.so，无法运行 NanoTrack v2 RKNN 推理。");
}

NanoTrackRknnSession::~NanoTrackRknnSession() = default;

std::vector<float> NanoTrackRknnSession::extractTemplate(const std::vector<float> &)
{
    throw std::runtime_error("RKNN 不可用。");
}

std::vector<float> NanoTrackRknnSession::extractSearch(const std::vector<float> &)
{
    throw std::runtime_error("RKNN 不可用。");
}

NanoTrackHeadOutput NanoTrackRknnSession::runHead(const std::vector<float> &,
                                                  const std::vector<float> &)
{
    throw std::runtime_error("RKNN 不可用。");
}

std::string NanoTrackRknnSession::coreMaskName() const { return "none"; }
bool NanoTrackRknnSession::isAvailable() { return false; }

#endif
