#include <benchmark/benchmark.h>

#include <cstddef>
#include <cstdint>
#include <future>
#include <latch>
#include <vector>

#include "single_queue_pool.hpp"
#include "ws/thread_pool.hpp"

namespace {

void spin(int iterations) {
    for (int i = 0; i < iterations; ++i) {
        benchmark::DoNotOptimize(i);
    }
}

// Many tiny tasks from one outside thread: mostly queue and wake-up overhead.
template <class Pool>
void PostTiny(benchmark::State& state) {
    constexpr int kTasks = 10'000;
    Pool pool(static_cast<std::size_t>(state.range(0)));

    for (auto _ : state) {
        std::latch done(kTasks);
        for (int i = 0; i < kTasks; ++i) {
            pool.post([&done] { done.count_down(); });
        }
        done.wait();
    }
    state.SetItemsProcessed(state.iterations() * kTasks);
}

void SubmitTiny(benchmark::State& state) {
    constexpr int kTasks = 10'000;
    ws::ThreadPool pool(static_cast<std::size_t>(state.range(0)));
    std::vector<std::future<int>> results;
    results.reserve(kTasks);

    for (auto _ : state) {
        for (int i = 0; i < kTasks; ++i) {
            results.push_back(pool.submit([i] { return i; }));
        }
        for (auto& result : results) {
            benchmark::DoNotOptimize(result.get());
        }
        results.clear();
    }
    state.SetItemsProcessed(state.iterations() * kTasks);
}

template <class Pool>
void split(Pool& pool, int depth, std::latch& leaves) {
    if (depth == 0) {
        spin(200);
        leaves.count_down();
        return;
    }
    pool.post([&pool, depth, &leaves] { split(pool, depth - 1, leaves); });
    split(pool, depth - 1, leaves);
}

// Recursive fork-join. Workers feed themselves and only steal occasionally.
template <class Pool>
void ForkJoin(benchmark::State& state) {
    constexpr int kDepth = 14;
    Pool pool(static_cast<std::size_t>(state.range(0)));

    for (auto _ : state) {
        std::latch leaves(1 << kDepth);
        pool.post([&] { split(pool, kDepth, leaves); });
        leaves.wait();
    }
    state.SetItemsProcessed(state.iterations() * (1 << kDepth));
}

// All tasks start on a single worker's deque and their cost varies 20x, so
// the other workers get nothing unless they steal.
template <class Pool>
void Uneven(benchmark::State& state) {
    constexpr int kTasks = 200;
    Pool pool(static_cast<std::size_t>(state.range(0)));

    for (auto _ : state) {
        std::latch done(kTasks);
        pool.post([&] {
            for (int i = 0; i < kTasks; ++i) {
                pool.post([&done, i] {
                    spin(i % 20 == 0 ? 200'000 : 10'000);
                    done.count_down();
                });
            }
        });
        done.wait();
    }
    state.SetItemsProcessed(state.iterations() * kTasks);
}

void thread_counts(benchmark::Benchmark* bench) {
    bench->ArgName("threads")->RangeMultiplier(2)->Range(1, 16)->UseRealTime();
}

BENCHMARK(PostTiny<ws::ThreadPool>)->Apply(thread_counts);
BENCHMARK(PostTiny<SingleQueuePool>)->Apply(thread_counts);
BENCHMARK(SubmitTiny)->Apply(thread_counts);
BENCHMARK(ForkJoin<ws::ThreadPool>)->Apply(thread_counts);
BENCHMARK(ForkJoin<SingleQueuePool>)->Apply(thread_counts);
BENCHMARK(Uneven<ws::ThreadPool>)->Apply(thread_counts);
BENCHMARK(Uneven<SingleQueuePool>)->Apply(thread_counts);

}  // namespace
