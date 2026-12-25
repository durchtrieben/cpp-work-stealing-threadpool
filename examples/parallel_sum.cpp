#include <cstddef>
#include <cstdint>
#include <iostream>
#include <numeric>
#include <span>
#include <stdexcept>
#include <vector>

#include "ws/thread_pool.hpp"

namespace {

std::int64_t parallel_sum(ws::ThreadPool& pool, std::span<const int> values) {
    constexpr std::size_t kSerialCutoff = 10'000;
    if (values.size() <= kSerialCutoff) {
        return std::accumulate(values.begin(), values.end(), std::int64_t{0});
    }

    const auto half = values.size() / 2;
    auto right = pool.submit(
        [&pool, tail = values.subspan(half)] { return parallel_sum(pool, tail); });
    const auto left = parallel_sum(pool, values.first(half));

    pool.wait(right);  // a plain right.get() here could deadlock the pool
    return left + right.get();
}

}  // namespace

int main() {
    ws::ThreadPool pool;

    std::vector<int> values(5'000'000);
    std::iota(values.begin(), values.end(), 1);

    auto total = pool.submit([&] { return parallel_sum(pool, values); });
    std::cout << "sum on " << pool.size() << " threads: " << total.get() << '\n';

    auto failing = pool.submit([]() -> int { throw std::runtime_error("boom"); });
    try {
        std::cout << failing.get() << '\n';
    } catch (const std::runtime_error& error) {
        std::cout << "task failed: " << error.what() << '\n';
    }
}
