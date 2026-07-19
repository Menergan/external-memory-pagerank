#pragma once

#include <algorithm>
#include <cstddef>
#include <thread>
#include <vector>

#ifdef EP_USE_OPENMP
#include <omp.h>
#endif

namespace ep {

template <class Function>
void parallel_ranges(std::size_t count, int requested_threads, Function function) {
    if (count == 0) return;
    const int threads = std::max(1, std::min<int>(requested_threads, static_cast<int>(count)));
#ifdef EP_USE_OPENMP
#pragma omp parallel num_threads(threads)
    {
        const int thread = omp_get_thread_num();
        const std::size_t begin = count * static_cast<std::size_t>(thread) /
                                  static_cast<std::size_t>(threads);
        const std::size_t end = count * static_cast<std::size_t>(thread + 1) /
                                static_cast<std::size_t>(threads);
        function(thread, begin, end);
    }
#else
    std::vector<std::thread> workers;
    workers.reserve(static_cast<std::size_t>(threads - 1));
    for (int thread = 1; thread < threads; ++thread) {
        workers.emplace_back([=, &function] {
            const std::size_t begin = count * static_cast<std::size_t>(thread) /
                                      static_cast<std::size_t>(threads);
            const std::size_t end = count * static_cast<std::size_t>(thread + 1) /
                                    static_cast<std::size_t>(threads);
            function(thread, begin, end);
        });
    }
    function(0, 0, count / static_cast<std::size_t>(threads));
    for (auto& worker : workers) worker.join();
#endif
}

}  // namespace ep
