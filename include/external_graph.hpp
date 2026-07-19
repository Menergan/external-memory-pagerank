#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace ep {

namespace fs = std::filesystem;

struct EdgeIds {
    std::int32_t from;
    std::int32_t to;
};

struct LocalEdge {
    std::uint32_t from;
    std::uint32_t to;
};

static_assert(sizeof(EdgeIds) == 8, "Unexpected EdgeIds padding");
static_assert(sizeof(LocalEdge) == 8, "Unexpected LocalEdge padding");

enum class HeaderMode { Auto, Yes, No };

struct BuildOptions {
    fs::path input;
    fs::path work_dir;
    std::uint64_t memory_bytes = 128ULL * 1024ULL * 1024ULL;
    int threads = 1;
    HeaderMode header = HeaderMode::Auto;
};

struct GraphMetadata {
    std::uint64_t vertex_count = 0;
    std::uint64_t edge_count = 0;
    std::uint32_t block_count = 0;
    std::uint64_t largest_block_vertices = 0;
    std::vector<std::uint64_t> block_sizes;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> shards;
};

class ExternalGraphBuilder {
public:
    explicit ExternalGraphBuilder(BuildOptions options);
    GraphMetadata build();

private:
    BuildOptions options_;
};

fs::path vertex_path(const fs::path& root, std::uint32_t block);
fs::path degree_path(const fs::path& root, std::uint32_t block);
fs::path edge_path(const fs::path& root, std::uint32_t source_block,
                   std::uint32_t destination_block);
fs::path rank_path(const fs::path& root, char set, std::uint32_t block);

}  // namespace ep
