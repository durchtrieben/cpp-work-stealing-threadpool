#include "ws/thread_pool.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <future>
#include <latch>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace std::chrono_literals;

// Returns once shutdown() (running on some other thread) has closed the pool.
void wait_until_closed(ws::ThreadPool& pool) {
    while (true) {
        try {
            pool.post([] {});
        } catch (const std::runtime_error&) {
            return;
        }
        std::this_thread::sleep_for(1ms);
    }
}

int fib(ws::ThreadPool& pool, int n) {
    if (n < 2) {
        return n;
    }
    auto first = pool.submit([&pool, n] { return fib(pool, n - 1); });
    const int second = fib(pool, n - 2);
    pool.wait(first);
    return first.get() + second;
}

void spawn_tree(ws::ThreadPool& pool, int depth, std::atomic<int>& leaves) {
    if (depth == 0) {
        ++leaves;
        return;
    }
    for (int i = 0; i < 2; ++i) {
        pool.post([&pool, depth, &leaves] { spawn_tree(pool, depth - 1, leaves); });
    }
}

TEST(ThreadPool, RejectsZeroThreads) {
    EXPECT_THROW(ws::ThreadPool pool(0), std::invalid_argument);
}

TEST(ThreadPool, ReturnsResults) {
    ws::ThreadPool pool(4);
    auto number = pool.submit([] { return 6 * 7; });
    auto text = pool.submit([] { return std::string("done"); });
    EXPECT_EQ(number.get(), 42);
    EXPECT_EQ(text.get(), "done");
}

TEST(ThreadPool, RunsEveryTaskExactlyOnceWithManyProducers) {
    constexpr int kProducers = 4;
    constexpr int kPerProducer = 5000;

    std::vector<std::atomic<int>> runs(kProducers * kPerProducer);
    {
        ws::ThreadPool pool(4);
        std::vector<std::jthread> producers;
        for (int p = 0; p < kProducers; ++p) {
            producers.emplace_back([&pool, &runs, p] {
                for (int i = 0; i < kPerProducer; ++i) {
                    pool.post([&runs, id = p * kPerProducer + i] { ++runs[id]; });
                }
            });
        }
        producers.clear();
    }

    for (const auto& count : runs) {
        ASSERT_EQ(count.load(), 1);
    }
}

TEST(ThreadPool, RunsNestedSubmits) {
    std::atomic<int> leaves{0};
    {
        ws::ThreadPool pool(4);
        spawn_tree(pool, 12, leaves);
    }
    EXPECT_EQ(leaves.load(), 1 << 12);
}

TEST(ThreadPool, PropagatesExceptionsAndKeepsWorking) {
    ws::ThreadPool pool(1);
    auto failing = pool.submit([] { throw std::runtime_error("bad input"); });
    EXPECT_THROW(failing.get(), std::runtime_error);
    EXPECT_EQ(pool.submit([] { return 1; }).get(), 1);
}

TEST(ThreadPool, AcceptsMoveOnlyCallablesAndResults) {
    ws::ThreadPool pool(2);
    auto input = std::make_unique<int>(5);
    auto output = pool.submit(
        [input = std::move(input)] { return std::make_unique<int>(*input + 1); });
    EXPECT_EQ(*output.get(), 6);
}

TEST(ThreadPool, SupportsReferenceResults) {
    ws::ThreadPool pool(2);
    int value = 0;
    auto ref = pool.submit([&value]() -> int& { return value; });
    EXPECT_EQ(&ref.get(), &value);
}

TEST(ThreadPool, IdleWorkerStealsFromBusyOne) {
    ws::ThreadPool pool(2);
    auto outer = pool.submit([&pool] {
        auto inner = pool.submit([] { return std::this_thread::get_id(); });
        // inner sits on this worker's deque and we block without helping,
        // so it can only run if the other worker steals it.
        return inner.get() != std::this_thread::get_id();
    });
    EXPECT_TRUE(outer.get());
}

TEST(ThreadPool, StealsFromEveryPositionInTheRing) {
    constexpr int kThreads = 4;
    ws::ThreadPool pool(kThreads);

    for (int round = 0; round < 20; ++round) {
        std::latch all_running(kThreads);
        auto root = pool.submit([&] {
            std::vector<std::future<std::thread::id>> children;
            for (int i = 0; i < kThreads - 1; ++i) {
                children.push_back(pool.submit([&all_running] {
                    all_running.arrive_and_wait();
                    return std::this_thread::get_id();
                }));
            }
            all_running.arrive_and_wait();

            std::set<std::thread::id> ids{std::this_thread::get_id()};
            for (auto& child : children) {
                ids.insert(child.get());
            }
            return ids.size();
        });
        ASSERT_EQ(root.get(), kThreads);
    }
}

TEST(ThreadPool, SingleThreadRunsOutsideTasksInOrder) {
    std::vector<int> order;
    {
        ws::ThreadPool pool(1);
        for (int i = 0; i < 100; ++i) {
            pool.post([&order, i] { order.push_back(i); });
        }
    }
    ASSERT_EQ(order.size(), 100u);
    for (int i = 0; i < 100; ++i) {
        EXPECT_EQ(order[i], i);
    }
}

TEST(ThreadPool, HelpingWaitAllowsRecursionOnOneThread) {
    ws::ThreadPool pool(1);
    auto result = pool.submit([&pool] { return fib(pool, 12); });
    EXPECT_EQ(result.get(), 144);
}

TEST(ThreadPool, HelpingWaitAllowsRecursionOnManyThreads) {
    ws::ThreadPool pool(4);
    auto result = pool.submit([&pool] { return fib(pool, 16); });
    EXPECT_EQ(result.get(), 987);
}

TEST(ThreadPool, WaitFromOutsideThePoolBlocksUntilReady) {
    ws::ThreadPool pool(2);
    std::atomic<bool> ran{false};
    auto done = pool.submit([&ran] {
        std::this_thread::sleep_for(10ms);
        ran = true;
    });
    pool.wait(done);
    EXPECT_TRUE(ran);
}

TEST(ThreadPool, ShutdownDrainsQueuedTasks) {
    ws::ThreadPool pool(1);
    std::promise<void> gate;
    std::atomic<int> runs{0};

    pool.post([opened = gate.get_future().share()] { opened.wait(); });
    for (int i = 0; i < 100; ++i) {
        pool.post([&runs] { ++runs; });
    }

    std::jthread closer([&pool] { pool.shutdown(); });
    wait_until_closed(pool);
    EXPECT_EQ(runs.load(), 0);

    gate.set_value();
    closer.join();
    EXPECT_EQ(runs.load(), 100);
}

TEST(ThreadPool, TasksMaySubmitWhileDraining) {
    ws::ThreadPool pool(2);
    std::promise<void> gate;

    auto parent = pool.submit([&pool, opened = gate.get_future().share()] {
        opened.wait();
        // Blocking without helping: the other worker must still be around,
        // even though the pool is closing and had nothing left for it.
        return pool.submit([] { return 7; }).get();
    });

    std::jthread closer([&pool] { pool.shutdown(); });
    wait_until_closed(pool);
    gate.set_value();

    EXPECT_EQ(parent.get(), 7);
}

TEST(ThreadPool, CaptureDestructorMaySubmit) {
    std::atomic<bool> ran{false};
    {
        ws::ThreadPool pool(1);
        auto on_release = [&pool, &ran](int* p) {
            delete p;
            pool.post([&ran] { ran = true; });
        };
        std::unique_ptr<int, decltype(on_release)> guard(new int(0), on_release);
        pool.post([guard = std::move(guard)] {});
    }
    EXPECT_TRUE(ran);
}

TEST(ThreadPool, RejectsOutsideWorkAfterShutdown) {
    ws::ThreadPool pool(2);
    pool.shutdown();
    EXPECT_THROW(pool.post([] {}), std::runtime_error);
    EXPECT_THROW((void)pool.submit([] { return 0; }), std::runtime_error);
    pool.shutdown();
}

TEST(ThreadPool, ShutdownFromWorkerThrows) {
    ws::ThreadPool pool(2);
    auto result = pool.submit([&pool] { pool.shutdown(); });
    EXPECT_THROW(result.get(), std::logic_error);
}

TEST(ThreadPool, WorkerOfAnotherPoolCountsAsOutside) {
    ws::ThreadPool closed(1);
    closed.shutdown();

    ws::ThreadPool other(1);
    auto result = other.submit([&closed] { closed.post([] {}); });
    EXPECT_THROW(result.get(), std::runtime_error);
}

TEST(ThreadPool, AcceptedTasksRunWhenShutdownRacesSubmit) {
    for (int round = 0; round < 100; ++round) {
        ws::ThreadPool pool(2);
        std::atomic<int> accepted{0};
        std::atomic<int> runs{0};

        std::vector<std::jthread> producers;
        for (int p = 0; p < 3; ++p) {
            producers.emplace_back([&] {
                try {
                    for (int i = 0; i < 200; ++i) {
                        pool.post([&runs] { ++runs; });
                        ++accepted;
                    }
                } catch (const std::runtime_error&) {
                }
            });
        }
        std::this_thread::yield();
        pool.shutdown();
        producers.clear();

        ASSERT_EQ(runs.load(), accepted.load());
    }
}

// Each round trip gives the workers a chance to fall asleep right as the next
// task arrives. A lost wake-up shows up as a test timeout.
TEST(ThreadPool, WakesUpForEverySingleTask) {
    ws::ThreadPool pool(3);
    for (int i = 0; i < 5000; ++i) {
        ASSERT_EQ(pool.submit([i] { return i; }).get(), i);
    }
}

TEST(ThreadPool, SurvivesRepeatedCreateAndDestroy) {
    std::atomic<int> runs{0};
    for (int i = 0; i < 200; ++i) {
        ws::ThreadPool pool(4);
        for (int j = 0; j < i % 4; ++j) {
            pool.post([&runs] { ++runs; });
        }
    }
    EXPECT_EQ(runs.load(), 50 * (0 + 1 + 2 + 3));
}

// Destroying a pool while its workers race each other for the last few tasks
// and drift off to sleep. A worker that misses the shutdown hangs the join.
TEST(ThreadPool, DestroyWhileWorkersAreGoingIdle) {
    std::atomic<int> runs{0};
    for (int i = 0; i < 1000; ++i) {
        ws::ThreadPool pool(4);
        for (int j = 0; j < 3; ++j) {
            pool.post([&runs] { ++runs; });
        }
        std::this_thread::yield();
    }
    EXPECT_EQ(runs.load(), 3000);
}

}  // namespace
