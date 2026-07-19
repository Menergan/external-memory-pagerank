#include "pagerank.hpp"
#include "parallel.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace ep {
namespace {

template <class T>
std::vector<T> read_vector(const fs::path& path) {
    const auto bytes = fs::file_size(path);
    if (bytes % sizeof(T) != 0) throw std::runtime_error("Corrupt file: " + path.string());
    std::vector<T> values(static_cast<std::size_t>(bytes / sizeof(T)));
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot open " + path.string());
    if (!values.empty()) {
        in.read(reinterpret_cast<char*>(values.data()),
                static_cast<std::streamsize>(bytes));
    }
    if (!in && !values.empty()) throw std::runtime_error("Cannot read " + path.string());
    return values;
}

template <class T>
void write_vector(const fs::path& path, const std::vector<T>& values) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("Cannot create " + path.string());
    if (!values.empty()) {
        out.write(reinterpret_cast<const char*>(values.data()),
                  static_cast<std::streamsize>(values.size() * sizeof(T)));
    }
    if (!out) throw std::runtime_error("Cannot write " + path.string());
}

void validate_state_sizes(const std::vector<double>& ranks,
                          const std::vector<std::uint64_t>& degrees,
                          std::uint64_t expected, std::uint32_t block) {
    if (ranks.size() != expected || degrees.size() != expected) {
        throw std::runtime_error("Invalid state size for block " + std::to_string(block));
    }
}

}  // namespace

PageRankResult run_pagerank(const GraphMetadata& graph,
                            const PageRankOptions& options) {
    if (graph.vertex_count == 0) throw std::runtime_error("Cannot rank an empty graph");
    fs::create_directories(options.work_dir / "ranks_a");
    fs::create_directories(options.work_dir / "ranks_b");

    const std::uint64_t estimated_peak = graph.largest_block_vertices *
        (8ULL * static_cast<std::uint64_t>(options.threads) + 40ULL) + 2ULL * 1024ULL * 1024ULL;
    if (estimated_peak > options.memory_bytes) {
        throw std::runtime_error("The selected block size exceeds the PageRank memory budget");
    }

    const double initial = 1.0 / static_cast<double>(graph.vertex_count);
    for (std::uint32_t block = 0; block < graph.block_count; ++block) {
        write_vector(rank_path(options.work_dir, 'a', block),
                     std::vector<double>(static_cast<std::size_t>(graph.block_sizes[block]), initial));
    }

    std::vector<std::vector<std::uint32_t>> sources_by_destination(graph.block_count);
    for (const auto& [source, destination] : graph.shards) {
        sources_by_destination[destination].push_back(source);
    }
    for (auto& sources : sources_by_destination) std::sort(sources.begin(), sources.end());

    char current = 'a';
    char next = 'b';
    PageRankResult result;
    const std::size_t edge_buffer_count = 64 * 1024;

    for (std::uint32_t iteration = 1; iteration <= options.max_iterations; ++iteration) {
        const auto iteration_start = std::chrono::steady_clock::now();
        double dangling_mass = 0.0;
        for (std::uint32_t block = 0; block < graph.block_count; ++block) {
            const auto ranks = read_vector<double>(rank_path(options.work_dir, current, block));
            const auto degrees = read_vector<std::uint64_t>(degree_path(options.work_dir, block));
            validate_state_sizes(ranks, degrees, graph.block_sizes[block], block);
            std::vector<double> dangling_parts(static_cast<std::size_t>(options.threads), 0.0);
            parallel_ranges(ranks.size(), options.threads,
                [&](int thread, std::size_t begin, std::size_t end) {
                    double sum = 0.0;
                    for (std::size_t i = begin; i < end; ++i) {
                        if (degrees[i] == 0) sum += ranks[i];
                    }
                    dangling_parts[static_cast<std::size_t>(thread)] = sum;
                });
            double block_dangling = 0.0;
            for (int thread = 0; thread < options.threads; ++thread) {
                block_dangling += dangling_parts[static_cast<std::size_t>(thread)];
            }
            dangling_mass += block_dangling;
        }

        const double base = (1.0 - options.damping) / static_cast<double>(graph.vertex_count) +
            options.damping * dangling_mass / static_cast<double>(graph.vertex_count);
        double residual = 0.0;

        for (std::uint32_t destination = 0; destination < graph.block_count; ++destination) {
            const std::size_t destination_size =
                static_cast<std::size_t>(graph.block_sizes[destination]);
            std::vector<std::vector<double>> local(
                static_cast<std::size_t>(options.threads),
                std::vector<double>(destination_size, 0.0));

            for (const std::uint32_t source : sources_by_destination[destination]) {
                const auto source_ranks =
                    read_vector<double>(rank_path(options.work_dir, current, source));
                const auto source_degrees =
                    read_vector<std::uint64_t>(degree_path(options.work_dir, source));
                validate_state_sizes(source_ranks, source_degrees, graph.block_sizes[source], source);

                const fs::path path = edge_path(options.work_dir, source, destination);
                std::ifstream edges(path, std::ios::binary);
                if (!edges) throw std::runtime_error("Cannot open edge shard " + path.string());
                std::vector<LocalEdge> buffer(edge_buffer_count);
                while (edges) {
                    edges.read(reinterpret_cast<char*>(buffer.data()),
                               static_cast<std::streamsize>(buffer.size() * sizeof(LocalEdge)));
                    const std::size_t count =
                        static_cast<std::size_t>(edges.gcount()) / sizeof(LocalEdge);
                    if (count == 0) break;
                    parallel_ranges(count, options.threads,
                        [&](int thread, std::size_t begin, std::size_t end) {
                            for (std::size_t i = begin; i < end; ++i) {
                                const LocalEdge edge = buffer[i];
                                if (edge.from >= source_ranks.size() ||
                                    edge.to >= destination_size ||
                                    source_degrees[edge.from] == 0) {
                                    continue;
                                }
                                local[static_cast<std::size_t>(thread)][edge.to] +=
                                    source_ranks[edge.from] /
                                    static_cast<double>(source_degrees[edge.from]);
                            }
                        });
                }
            }

            const auto old_ranks =
                read_vector<double>(rank_path(options.work_dir, current, destination));
            std::vector<double> new_ranks(destination_size, base);
            std::vector<double> residual_parts(static_cast<std::size_t>(options.threads), 0.0);
            parallel_ranges(destination_size, options.threads,
                [&](int worker, std::size_t begin, std::size_t end) {
                    double part = 0.0;
                    for (std::size_t i = begin; i < end; ++i) {
                        double incoming = 0.0;
                        for (int thread = 0; thread < options.threads; ++thread) {
                            incoming += local[static_cast<std::size_t>(thread)][i];
                        }
                        const double value = base + options.damping * incoming;
                        new_ranks[i] = value;
                        part += std::abs(value - old_ranks[i]);
                    }
                    residual_parts[static_cast<std::size_t>(worker)] = part;
                });
            double block_residual = 0.0;
            for (int thread = 0; thread < options.threads; ++thread) {
                block_residual += residual_parts[static_cast<std::size_t>(thread)];
            }
            residual += block_residual;
            write_vector(rank_path(options.work_dir, next, destination), new_ranks);
        }

        std::swap(current, next);
        result.iterations = iteration;
        result.residual = residual;
        result.converged = residual <= options.tolerance;
        const auto iteration_end = std::chrono::steady_clock::now();
        std::cout << "Iteration " << iteration << ": residual=" << std::setprecision(12)
                  << residual << ", dangling_mass=" << dangling_mass << ", time="
                  << std::chrono::duration<double>(iteration_end - iteration_start).count()
                  << " s\n";
        if (result.converged) break;
    }

    if (!options.output.parent_path().empty()) {
        fs::create_directories(options.output.parent_path());
    }
    std::ofstream output(options.output, std::ios::trunc);
    if (!output) throw std::runtime_error("Cannot create output " + options.output.string());
    output << "vertex,rank\n" << std::setprecision(17);
    double rank_sum = 0.0;
    for (std::uint32_t block = 0; block < graph.block_count; ++block) {
        const auto ids = read_vector<std::int32_t>(vertex_path(options.work_dir, block));
        const auto ranks = read_vector<double>(rank_path(options.work_dir, current, block));
        if (ids.size() != ranks.size()) throw std::runtime_error("Vertex/rank size mismatch");
        for (std::size_t i = 0; i < ids.size(); ++i) {
            output << ids[i] << ',' << ranks[i] << '\n';
            rank_sum += ranks[i];
        }
    }
    if (!output) throw std::runtime_error("Cannot write output " + options.output.string());
    result.rank_sum = rank_sum;
    return result;
}

}  // namespace ep
