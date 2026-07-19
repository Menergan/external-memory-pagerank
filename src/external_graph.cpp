#include "external_graph.hpp"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <queue>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ep {
namespace {

template <class T>
void checked_write(std::ostream& out, const T& value, const fs::path& path) {
    out.write(reinterpret_cast<const char*>(&value), sizeof(T));
    if (!out) throw std::runtime_error("Cannot write " + path.string());
}

template <class T>
std::vector<T> read_binary_vector(const fs::path& path) {
    const std::uintmax_t bytes = fs::file_size(path);
    if (bytes % sizeof(T) != 0) {
        throw std::runtime_error("Corrupt binary file: " + path.string());
    }
    std::vector<T> result(static_cast<std::size_t>(bytes / sizeof(T)));
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot open " + path.string());
    if (!result.empty()) {
        in.read(reinterpret_cast<char*>(result.data()),
                static_cast<std::streamsize>(bytes));
    }
    if (!in && !result.empty()) throw std::runtime_error("Cannot read " + path.string());
    return result;
}

template <class T>
void write_binary_vector(const fs::path& path, const std::vector<T>& values) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("Cannot create " + path.string());
    if (!values.empty()) {
        out.write(reinterpret_cast<const char*>(values.data()),
                  static_cast<std::streamsize>(values.size() * sizeof(T)));
    }
    if (!out) throw std::runtime_error("Cannot write " + path.string());
}

std::string trim(std::string_view text) {
    std::size_t first = 0;
    while (first < text.size() && std::isspace(static_cast<unsigned char>(text[first]))) ++first;
    std::size_t last = text.size();
    while (last > first && std::isspace(static_cast<unsigned char>(text[last - 1]))) --last;
    return std::string(text.substr(first, last - first));
}

std::string lower(std::string value) {
    for (char& ch : value) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return value;
}

bool is_header(std::string_view line) {
    const auto comma = line.find(',');
    if (comma == std::string_view::npos || line.find(',', comma + 1) != std::string_view::npos) {
        return false;
    }
    return lower(trim(line.substr(0, comma))) == "from" &&
           lower(trim(line.substr(comma + 1))) == "to";
}

std::optional<EdgeIds> parse_edge(std::string_view line) {
    const auto comma = line.find(',');
    if (comma == std::string_view::npos || line.find(',', comma + 1) != std::string_view::npos) {
        return std::nullopt;
    }
    const std::string left = trim(line.substr(0, comma));
    const std::string right = trim(line.substr(comma + 1));
    if (left.empty() || right.empty()) return std::nullopt;
    EdgeIds edge{};
    const auto from = std::from_chars(left.data(), left.data() + left.size(), edge.from);
    const auto to = std::from_chars(right.data(), right.data() + right.size(), edge.to);
    if (from.ec != std::errc{} || from.ptr != left.data() + left.size() ||
        to.ec != std::errc{} || to.ptr != right.data() + right.size()) {
        return std::nullopt;
    }
    return edge;
}

std::uint64_t mix64(std::uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30U)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27U)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31U);
}

std::uint32_t vertex_block(std::int32_t id, std::uint32_t block_count) {
    const auto raw = static_cast<std::uint32_t>(id);
    return static_cast<std::uint32_t>(mix64(raw) % block_count);
}

std::string padded(std::uint32_t value) {
    std::ostringstream out;
    out << std::setw(8) << std::setfill('0') << value;
    return out.str();
}

class WriterPool {
public:
    explicit WriterPool(std::size_t limit = 48) : limit_(limit) {}

    template <class T>
    void write(const fs::path& path, const T& value) {
        auto& stream = get(path);
        checked_write(stream, value, path);
    }

    void close_all() { entries_.clear(); }

private:
    struct Entry {
        std::unique_ptr<std::ofstream> stream;
        std::uint64_t stamp = 0;
    };

    std::ofstream& get(const fs::path& path) {
        const std::string key = path.string();
        auto it = entries_.find(key);
        if (it == entries_.end()) {
            if (entries_.size() >= limit_) {
                auto oldest = entries_.begin();
                for (auto candidate = entries_.begin(); candidate != entries_.end(); ++candidate) {
                    if (candidate->second.stamp < oldest->second.stamp) oldest = candidate;
                }
                entries_.erase(oldest);
            }
            auto out = std::make_unique<std::ofstream>(path, std::ios::binary | std::ios::app);
            if (!*out) throw std::runtime_error("Cannot open " + path.string());
            it = entries_.emplace(key, Entry{std::move(out), 0}).first;
        }
        it->second.stamp = ++stamp_;
        return *it->second.stream;
    }

    std::size_t limit_;
    std::uint64_t stamp_ = 0;
    std::unordered_map<std::string, Entry> entries_;
};

fs::path run_path(const fs::path& dir, std::size_t pass, std::size_t number) {
    return dir / ("ids_p" + std::to_string(pass) + "_r" + std::to_string(number) + ".bin");
}

void merge_unique_runs(const std::vector<fs::path>& inputs, const fs::path& output) {
    struct Item {
        std::int32_t value;
        std::size_t run;
    };
    struct Greater {
        bool operator()(const Item& a, const Item& b) const { return a.value > b.value; }
    };

    std::vector<std::ifstream> streams;
    streams.reserve(inputs.size());
    std::priority_queue<Item, std::vector<Item>, Greater> queue;
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        streams.emplace_back(inputs[i], std::ios::binary);
        if (!streams.back()) throw std::runtime_error("Cannot open sort run " + inputs[i].string());
        std::int32_t value = 0;
        if (streams.back().read(reinterpret_cast<char*>(&value), sizeof(value))) {
            queue.push({value, i});
        }
    }
    std::ofstream out(output, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("Cannot create sort run " + output.string());
    bool have_last = false;
    std::int32_t last = 0;
    while (!queue.empty()) {
        const Item item = queue.top();
        queue.pop();
        if (!have_last || item.value != last) {
            checked_write(out, item.value, output);
            last = item.value;
            have_last = true;
        }
        std::int32_t next = 0;
        if (streams[item.run].read(reinterpret_cast<char*>(&next), sizeof(next))) {
            queue.push({next, item.run});
        }
    }
}

fs::path external_unique_ids(const fs::path& input, const fs::path& temp_dir,
                             std::uint64_t memory_bytes) {
    fs::create_directories(temp_dir);
    const std::uint64_t chunk_bytes = std::max<std::uint64_t>(256 * 1024, memory_bytes / 4);
    const std::size_t capacity = static_cast<std::size_t>(chunk_bytes / sizeof(std::int32_t));
    std::ifstream in(input, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot open " + input.string());

    std::vector<fs::path> runs;
    std::vector<std::int32_t> values(capacity);
    std::size_t run_number = 0;
    while (in) {
        in.read(reinterpret_cast<char*>(values.data()),
                static_cast<std::streamsize>(values.size() * sizeof(std::int32_t)));
        const std::size_t count = static_cast<std::size_t>(in.gcount()) / sizeof(std::int32_t);
        if (count == 0) break;
        values.resize(count);
        std::sort(values.begin(), values.end());
        values.erase(std::unique(values.begin(), values.end()), values.end());
        const fs::path path = run_path(temp_dir, 0, run_number++);
        write_binary_vector(path, values);
        runs.push_back(path);
        values.resize(capacity);
    }
    if (runs.empty()) throw std::runtime_error("The graph contains no edges or vertices");

    constexpr std::size_t fan_in = 32;
    std::size_t pass = 1;
    while (runs.size() > 1) {
        std::vector<fs::path> next;
        for (std::size_t first = 0; first < runs.size(); first += fan_in) {
            const std::size_t last = std::min(runs.size(), first + fan_in);
            std::vector<fs::path> group(runs.begin() + static_cast<std::ptrdiff_t>(first),
                                        runs.begin() + static_cast<std::ptrdiff_t>(last));
            const fs::path merged = run_path(temp_dir, pass, next.size());
            merge_unique_runs(group, merged);
            next.push_back(merged);
            for (const auto& path : group) fs::remove(path);
        }
        runs = std::move(next);
        ++pass;
    }
    const fs::path result = temp_dir / "vertices_sorted.bin";
    fs::rename(runs.front(), result);
    return result;
}

std::unordered_map<std::int32_t, std::uint32_t>
make_local_index(const std::vector<std::int32_t>& ids) {
    if (ids.size() > std::numeric_limits<std::uint32_t>::max()) {
        throw std::runtime_error("A vertex block is too large for uint32 local indexes");
    }
    std::unordered_map<std::int32_t, std::uint32_t> result;
    result.max_load_factor(0.7F);
    result.reserve(ids.size());
    for (std::size_t i = 0; i < ids.size(); ++i) {
        result.emplace(ids[i], static_cast<std::uint32_t>(i));
    }
    return result;
}

void ensure_new_or_empty_directory(const fs::path& path) {
    if (fs::exists(path)) {
        if (!fs::is_directory(path)) {
            throw std::runtime_error("Work path is not a directory: " + path.string());
        }
        if (fs::directory_iterator(path) != fs::directory_iterator()) {
            throw std::runtime_error("Work directory must be empty: " + path.string());
        }
    } else {
        fs::create_directories(path);
    }
}

}  // namespace

fs::path vertex_path(const fs::path& root, std::uint32_t block) {
    return root / "vertices" / ("v_" + padded(block) + ".bin");
}

fs::path degree_path(const fs::path& root, std::uint32_t block) {
    return root / "degrees" / ("d_" + padded(block) + ".bin");
}

fs::path edge_path(const fs::path& root, std::uint32_t source_block,
                   std::uint32_t destination_block) {
    return root / "edges" /
           ("e_" + padded(source_block) + "_" + padded(destination_block) + ".bin");
}

fs::path rank_path(const fs::path& root, char set, std::uint32_t block) {
    return root / (std::string("ranks_") + set) / ("r_" + padded(block) + ".bin");
}

ExternalGraphBuilder::ExternalGraphBuilder(BuildOptions options) : options_(std::move(options)) {}

GraphMetadata ExternalGraphBuilder::build() {
    if (!fs::exists(options_.input)) {
        throw std::runtime_error("Input does not exist: " + options_.input.string());
    }
    ensure_new_or_empty_directory(options_.work_dir);
    fs::create_directories(options_.work_dir / "tmp_sort");
    fs::create_directories(options_.work_dir / "vertices");
    fs::create_directories(options_.work_dir / "degrees");
    fs::create_directories(options_.work_dir / "raw_shards");
    fs::create_directories(options_.work_dir / "edges");

    const fs::path raw_edges = options_.work_dir / "raw_edges.bin";
    const fs::path raw_ids = options_.work_dir / "vertex_ids.bin";
    std::ifstream csv(options_.input);
    if (!csv) throw std::runtime_error("Cannot open input: " + options_.input.string());
    std::ofstream edge_out(raw_edges, std::ios::binary | std::ios::trunc);
    std::ofstream id_out(raw_ids, std::ios::binary | std::ios::trunc);
    if (!edge_out || !id_out) throw std::runtime_error("Cannot create preprocessing files");

    GraphMetadata metadata;
    std::string line;
    std::uint64_t line_number = 0;
    bool first_content_line = true;
    while (std::getline(csv, line)) {
        ++line_number;
        if (line_number == 1 && line.size() >= 3 &&
            static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB &&
            static_cast<unsigned char>(line[2]) == 0xBF) {
            line.erase(0, 3);
        }
        if (trim(line).empty()) continue;
        if (first_content_line) {
            first_content_line = false;
            if (options_.header == HeaderMode::Yes ||
                (options_.header == HeaderMode::Auto && is_header(line))) {
                continue;
            }
        }
        const auto edge = parse_edge(line);
        if (!edge) {
            throw std::runtime_error("Invalid CSV edge at line " + std::to_string(line_number));
        }
        checked_write(edge_out, *edge, raw_edges);
        checked_write(id_out, edge->from, raw_ids);
        checked_write(id_out, edge->to, raw_ids);
        ++metadata.edge_count;
    }
    edge_out.close();
    id_out.close();
    if (metadata.edge_count == 0) {
        throw std::runtime_error("Input contains no edges, isolated vertices cannot be inferred from edge CSV");
    }

    const fs::path sorted_ids = external_unique_ids(raw_ids, options_.work_dir / "tmp_sort",
                                                    options_.memory_bytes);
    fs::remove(raw_ids);
    metadata.vertex_count = fs::file_size(sorted_ids) / sizeof(std::int32_t);

    const std::uint64_t bytes_per_vertex =
        160ULL + 8ULL * static_cast<std::uint64_t>(options_.threads + 1);
    const std::uint64_t target_vertices =
        std::max<std::uint64_t>(1024, options_.memory_bytes / (2ULL * bytes_per_vertex));
    std::uint64_t blocks64 = (metadata.vertex_count + target_vertices - 1) / target_vertices;
    blocks64 = std::max<std::uint64_t>(1, blocks64);
    if (blocks64 > std::numeric_limits<std::uint32_t>::max()) {
        throw std::runtime_error("Too many vertex blocks");
    }

    for (;;) {
        metadata.block_count = static_cast<std::uint32_t>(blocks64);
        metadata.block_sizes.assign(metadata.block_count, 0);
        fs::remove_all(options_.work_dir / "vertices");
        fs::create_directories(options_.work_dir / "vertices");
        WriterPool writers;
        std::ifstream vertices(sorted_ids, std::ios::binary);
        std::int32_t id = 0;
        while (vertices.read(reinterpret_cast<char*>(&id), sizeof(id))) {
            const auto block = vertex_block(id, metadata.block_count);
            writers.write(vertex_path(options_.work_dir, block), id);
            ++metadata.block_sizes[block];
        }
        writers.close_all();
        metadata.largest_block_vertices =
            *std::max_element(metadata.block_sizes.begin(), metadata.block_sizes.end());
        if (metadata.largest_block_vertices <= target_vertices * 5 / 4 + 1) break;
        blocks64 *= 2;
        if (blocks64 > std::numeric_limits<std::uint32_t>::max()) {
            throw std::runtime_error("Cannot create memory-bounded vertex blocks");
        }
    }
    for (std::uint32_t block = 0; block < metadata.block_count; ++block) {
        const fs::path path = vertex_path(options_.work_dir, block);
        if (!fs::exists(path)) {
            std::ofstream empty(path, std::ios::binary);
            if (!empty) throw std::runtime_error("Cannot create " + path.string());
        }
    }
    fs::remove_all(options_.work_dir / "tmp_sort");

    std::unordered_set<std::uint64_t> shard_keys;
    WriterPool shard_writers;
    std::ifstream raw_in(raw_edges, std::ios::binary);
    EdgeIds raw{};
    while (raw_in.read(reinterpret_cast<char*>(&raw), sizeof(raw))) {
        const auto source = vertex_block(raw.from, metadata.block_count);
        const auto destination = vertex_block(raw.to, metadata.block_count);
        const std::uint64_t key = (static_cast<std::uint64_t>(source) << 32U) | destination;
        shard_keys.insert(key);
        const fs::path path = options_.work_dir / "raw_shards" /
            ("e_" + padded(source) + "_" + padded(destination) + ".bin");
        shard_writers.write(path, raw);
    }
    shard_writers.close_all();
    fs::remove(raw_edges);

    metadata.shards.reserve(shard_keys.size());
    for (const std::uint64_t key : shard_keys) {
        metadata.shards.emplace_back(static_cast<std::uint32_t>(key >> 32U),
                                     static_cast<std::uint32_t>(key));
    }
    std::sort(metadata.shards.begin(), metadata.shards.end());

    std::size_t shard_position = 0;
    for (std::uint32_t source = 0; source < metadata.block_count; ++source) {
        const auto source_ids = read_binary_vector<std::int32_t>(vertex_path(options_.work_dir, source));
        const auto source_index = make_local_index(source_ids);
        std::vector<std::uint64_t> degrees(source_ids.size(), 0);

        while (shard_position < metadata.shards.size() &&
               metadata.shards[shard_position].first == source) {
            const auto destination = metadata.shards[shard_position].second;
            const auto destination_ids =
                read_binary_vector<std::int32_t>(vertex_path(options_.work_dir, destination));
            const auto destination_index = make_local_index(destination_ids);
            const fs::path raw_path = options_.work_dir / "raw_shards" /
                ("e_" + padded(source) + "_" + padded(destination) + ".bin");
            const fs::path final_path = edge_path(options_.work_dir, source, destination);
            std::ifstream in(raw_path, std::ios::binary);
            std::ofstream out(final_path, std::ios::binary | std::ios::trunc);
            if (!in || !out) throw std::runtime_error("Cannot convert edge shard");
            EdgeIds edge{};
            while (in.read(reinterpret_cast<char*>(&edge), sizeof(edge))) {
                const auto from = source_index.find(edge.from);
                const auto to = destination_index.find(edge.to);
                if (from == source_index.end() || to == destination_index.end()) {
                    throw std::runtime_error("Internal vertex indexing error");
                }
                const LocalEdge local{from->second, to->second};
                checked_write(out, local, final_path);
                ++degrees[local.from];
            }
            in.close();
            out.close();
            fs::remove(raw_path);
            ++shard_position;
        }
        write_binary_vector(degree_path(options_.work_dir, source), degrees);
    }
    fs::remove_all(options_.work_dir / "raw_shards");
    return metadata;
}

}  // namespace ep
