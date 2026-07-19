#include "external_graph.hpp"
#include "pagerank.hpp"

#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

namespace {

struct CliOptions {
    std::filesystem::path input;
    std::filesystem::path output;
    std::filesystem::path work_dir;
    std::uint64_t memory_mb = 128;
    int threads = 0;
    double damping = 0.85;
    double tolerance = 1e-8;
    std::uint32_t max_iterations = 100;
    ep::HeaderMode header = ep::HeaderMode::Auto;
};

void print_usage(std::ostream& out) {
    out << "External-memory PageRank for an unweighted directed CSV graph\n\n"
        << "Usage:\n"
        << "  external_pagerank --input edges.csv --output pagerank.csv "
           "--work-dir work [options]\n\n"
        << "Required:\n"
        << "  --input PATH             CSV with from,to int32 columns\n"
        << "  --output PATH            Result CSV (vertex,rank)\n"
        << "  --work-dir PATH          New or empty directory on SSD\n\n"
        << "Options:\n"
        << "  --memory-mb N            Algorithm memory budget, default 128\n"
        << "  --threads N              Worker threads, default all CPUs\n"
        << "  --damping X              PageRank damping, default 0.85\n"
        << "  --tolerance X            L1 stopping tolerance, default 1e-8\n"
        << "  --max-iterations N       Default 100\n"
        << "  --header auto|yes|no     CSV header handling, default auto\n"
        << "  --help                    Show this message\n";
}

template <class T>
T parse_integer(std::string_view value, std::string_view option) {
    T result{};
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
        throw std::runtime_error("Invalid integer for " + std::string(option) + ": " +
                                 std::string(value));
    }
    return result;
}

double parse_double(std::string_view value, std::string_view option) {
    std::size_t used = 0;
    const std::string text(value);
    double result = 0.0;
    try {
        result = std::stod(text, &used);
    } catch (const std::exception&) {
        throw std::runtime_error("Invalid number for " + std::string(option) + ": " + text);
    }
    if (used != text.size() || !std::isfinite(result)) {
        throw std::runtime_error("Invalid number for " + std::string(option) + ": " + text);
    }
    return result;
}

CliOptions parse_cli(int argc, char** argv) {
    CliOptions options;
    bool help = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--help" || arg == "-h") {
            help = true;
            continue;
        }
        if (i + 1 >= argc) {
            throw std::runtime_error("Missing value after " + std::string(arg));
        }
        const std::string_view value(argv[++i]);
        if (arg == "--input") options.input = value;
        else if (arg == "--output") options.output = value;
        else if (arg == "--work-dir") options.work_dir = value;
        else if (arg == "--memory-mb") options.memory_mb = parse_integer<std::uint64_t>(value, arg);
        else if (arg == "--threads") options.threads = parse_integer<int>(value, arg);
        else if (arg == "--damping") options.damping = parse_double(value, arg);
        else if (arg == "--tolerance") options.tolerance = parse_double(value, arg);
        else if (arg == "--max-iterations") options.max_iterations = parse_integer<std::uint32_t>(value, arg);
        else if (arg == "--header") {
            if (value == "auto") options.header = ep::HeaderMode::Auto;
            else if (value == "yes") options.header = ep::HeaderMode::Yes;
            else if (value == "no") options.header = ep::HeaderMode::No;
            else throw std::runtime_error("--header must be auto, yes, or no");
        } else {
            throw std::runtime_error("Unknown option: " + std::string(arg));
        }
    }
    if (help) {
        print_usage(std::cout);
        std::exit(0);
    }
    if (options.input.empty() || options.output.empty() || options.work_dir.empty()) {
        throw std::runtime_error("--input, --output, and --work-dir are required");
    }
    if (options.memory_mb < 4) throw std::runtime_error("--memory-mb must be at least 4");
    if (options.threads < 0) throw std::runtime_error("--threads must be positive");
    if (options.threads == 0) {
        options.threads = static_cast<int>(std::thread::hardware_concurrency());
    }
    if (options.threads < 1) options.threads = 1;
    if (!(options.damping > 0.0 && options.damping < 1.0)) {
        throw std::runtime_error("--damping must be between 0 and 1");
    }
    if (!(options.tolerance > 0.0)) throw std::runtime_error("--tolerance must be positive");
    if (options.max_iterations == 0) throw std::runtime_error("--max-iterations must be positive");
    return options;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        const CliOptions cli = parse_cli(argc, argv);
        const auto memory_bytes = cli.memory_mb * 1024ULL * 1024ULL;
        std::cout << "External PageRank\n"
                  << "  threads: " << cli.threads << "\n"
                  << "  memory budget: " << cli.memory_mb << " MiB\n";

        const auto build_start = std::chrono::steady_clock::now();
        ep::ExternalGraphBuilder builder({cli.input, cli.work_dir, memory_bytes,
                                          cli.threads, cli.header});
        ep::GraphMetadata graph = builder.build();
        const auto build_end = std::chrono::steady_clock::now();
        std::cout << "Graph prepared: " << graph.vertex_count << " vertices, "
                  << graph.edge_count << " edges, " << graph.block_count << " blocks, "
                  << graph.shards.size() << " non-empty shards\n"
                  << "Preparation time: "
                  << std::chrono::duration<double>(build_end - build_start).count() << " s\n";

        ep::PageRankOptions pr;
        pr.work_dir = cli.work_dir;
        pr.output = cli.output;
        pr.damping = cli.damping;
        pr.tolerance = cli.tolerance;
        pr.max_iterations = cli.max_iterations;
        pr.memory_bytes = memory_bytes;
        pr.threads = cli.threads;

        const auto run_start = std::chrono::steady_clock::now();
        const ep::PageRankResult result = ep::run_pagerank(graph, pr);
        const auto run_end = std::chrono::steady_clock::now();

        std::cout << std::setprecision(12)
                  << "Finished: iterations=" << result.iterations
                  << ", residual=" << result.residual
                  << ", rank_sum=" << result.rank_sum
                  << ", converged=" << (result.converged ? "yes" : "no") << "\n"
                  << "PageRank time: "
                  << std::chrono::duration<double>(run_end - run_start).count() << " s\n"
                  << "Output: " << cli.output << "\n";
        return result.converged ? 0 : 2;
    } catch (const std::exception& error) {
        std::cerr << "Error: " << error.what() << "\n";
        return 1;
    }
}
