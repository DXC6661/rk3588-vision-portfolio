#include "nanotrack_rknn_session.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <sstream>
#include <string>
#include <vector>

namespace {

struct Stats {
    double mean = 0.0, p50 = 0.0, p95 = 0.0, p99 = 0.0, min = 0.0, fps = 0.0;
};

Stats summarize(std::vector<double> v)
{
    Stats s;
    if (v.empty()) return s;
    std::sort(v.begin(), v.end());
    s.min = v.front();
    s.mean = std::accumulate(v.begin(), v.end(), 0.0) / double(v.size());
    auto pct = [&](double q) {
        return v[std::min(v.size() - 1U, static_cast<std::size_t>(std::floor(q * double(v.size() - 1U))))];
    };
    s.p50 = pct(0.50);
    s.p95 = pct(0.95);
    s.p99 = pct(0.99);
    s.fps = (s.mean > 0.0) ? (1000.0 / s.mean) : 0.0;
    return s;
}

void printStats(const std::string &label, const Stats &s)
{
    std::cout << std::fixed << std::setprecision(3)
              << "  " << std::left << std::setw(24) << label
              << " mean=" << std::setw(6) << s.mean << " ms"
              << " | p50=" << std::setw(6) << s.p50 << " ms"
              << " | p99=" << std::setw(6) << s.p99 << " ms"
              << " | min=" << std::setw(6) << s.min << " ms"
              << " | FPS=" << std::setprecision(1) << s.fps
              << std::endl;
}

} // namespace

int main(int argc, char **argv)
{
    if (argc < 2) {
        std::cerr << "Usage: bench_nanotrack_rknn <models_dir> [--iters 200] [--cores 0,01,012]" << std::endl;
        return 2;
    }

    const std::string dir = argv[1];
    const std::string b127 = dir + "/nanotrack_v2_backbone_127.rknn";
    const std::string b255 = dir + "/nanotrack_v2_backbone_255.rknn";
    const std::string head = dir + "/nanotrack_v2_head.rknn";
    int iters = 200;
    std::vector<std::string> cores = {"0", "01", "012"};

    for (int i = 2; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--iters" && i + 1 < argc) iters = std::max(10, std::atoi(argv[++i]));
        else if (a == "--cores" && i + 1 < argc) {
            cores.clear();
            std::stringstream ss(argv[++i]);
            std::string item;
            while (std::getline(ss, item, ',')) if (!item.empty()) cores.push_back(item);
        }
    }

    std::vector<float> tmpl(3U * 127U * 127U, 128.0F);
    std::vector<float> search(3U * 255U * 255U, 128.0F);

    std::cout << "=== RK3588S NanoTrack v2 RKNN Benchmark ===" << std::endl;
    for (const std::string &core : cores) {
        std::cout << "\n--- NPU core_mask=" << core << " ---" << std::endl;
        try {
            NanoTrackRknnSession sess(b127, b255, head, core);
            std::vector<float> zFeat = sess.extractTemplate(tmpl);
            for (int w = 0; w < 20; ++w) {
                auto xFeat = sess.extractSearch(search);
                (void)sess.runHead(zFeat, xFeat);
            }

            std::vector<double> tInit, tBack, tHead, tTotal;
            for (int k = 0; k < 30; ++k) {
                const auto t0 = std::chrono::steady_clock::now();
                zFeat = sess.extractTemplate(tmpl);
                const auto t1 = std::chrono::steady_clock::now();
                tInit.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
            }
            for (int k = 0; k < iters; ++k) {
                const auto t0 = std::chrono::steady_clock::now();
                const auto xFeat = sess.extractSearch(search);
                const auto t1 = std::chrono::steady_clock::now();
                (void)sess.runHead(zFeat, xFeat);
                const auto t2 = std::chrono::steady_clock::now();
                tBack.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
                tHead.push_back(std::chrono::duration<double, std::milli>(t2 - t1).count());
                tTotal.push_back(std::chrono::duration<double, std::milli>(t2 - t0).count());
            }
            printStats("backbone_127 (once)", summarize(tInit));
            printStats("backbone_255 (per-frame)", summarize(tBack));
            printStats("head         (per-frame)", summarize(tHead));
            printStats("TOTAL        (per-frame)", summarize(tTotal));
        } catch (const std::exception &e) {
            std::cerr << "  ERROR (core=" << core << "): " << e.what() << std::endl;
        }
    }
    return 0;
}
