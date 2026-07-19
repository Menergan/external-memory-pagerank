#pragma once

#include "external_graph.hpp"

#include <cstdint>
#include <filesystem>

namespace ep {

struct PageRankOptions {
    fs::path work_dir;
    fs::path output;
    double damping = 0.85;
    double tolerance = 1e-8;
    std::uint32_t max_iterations = 100;
    std::uint64_t memory_bytes = 128ULL * 1024ULL * 1024ULL;
    int threads = 1;
};

struct PageRankResult {
    std::uint32_t iterations = 0;
    double residual = 0.0;
    double rank_sum = 0.0;
    bool converged = false;
};

PageRankResult run_pagerank(const GraphMetadata& graph,
                            const PageRankOptions& options);

}  // namespace ep
