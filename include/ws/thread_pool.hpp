#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <stop_token>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "ws/task.hpp"

namespace ws {

class ThreadPool {
public:
    // Throws std::invalid_argument if thread_count is 0.
    explicit ThreadPool(std::size_t thread_count = default_thread_count());

    // Runs everything still queued, then joins. See shutdown().
    ~ThreadPool();

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    // Throws std::runtime_error once shutdown has started, unless the caller
    // is one of this pool's own workers.
    template <class F>
    [[nodiscard]] auto submit(F&& fn)
        -> std::future<std::invoke_result_t<std::decay_t<F>&>>;

    // Fire and forget. Same rules as submit(), but there is nowhere to deliver
    // an exception, so one escaping fn calls std::terminate.
    template <class F>
    void post(F&& fn) {
        enqueue(detail::Task(std::forward<F>(fn)));
    }

    // Like future.wait(), except that a worker of this pool keeps running
    // queued tasks in the meantime. Use it when a task waits on its subtasks.
    template <class T>
    void wait(const std::future<T>& future);

    // Stops accepting outside work, drains the queues and joins the workers.
    // Safe to call more than once; throws std::logic_error from a worker.
    void shutdown();

    std::size_t size() const { return queues_.size(); }

    static std::size_t default_thread_count();

private:
    struct WorkQueue;

    // state_ packs a "closed" flag and the number of unfinished tasks, so that
    // accepting a task and closing the pool can't interleave badly.
    static constexpr std::uint64_t kClosed = 1;
    static constexpr std::uint64_t kOneTask = 2;

    void enqueue(detail::Task task);
    detail::Task take(std::size_t index);
    bool run_one(std::size_t index) noexcept;
    void finish_one();
    void worker_loop(std::stop_token stop, std::size_t index);
    bool on_worker_thread() const;
    bool run_one_here();

    std::vector<std::unique_ptr<WorkQueue>> queues_;

    std::atomic<std::uint64_t> state_{0};
    std::atomic<std::size_t> queued_{0};
    std::atomic<std::size_t> sleepers_{0};
    std::atomic<std::size_t> next_queue_{0};

    std::mutex sleep_mutex_;
    std::condition_variable_any wake_;
    std::once_flag joined_;

    // Last member: the threads use everything above.
    std::vector<std::jthread> threads_;
};

template <class F>
auto ThreadPool::submit(F&& fn) -> std::future<std::invoke_result_t<std::decay_t<F>&>> {
    using Result = std::invoke_result_t<std::decay_t<F>&>;

    // Not std::packaged_task: MSVC's can't hold move-only callables.
    std::promise<Result> promise;
    auto future = promise.get_future();
    post([promise = std::move(promise), fn = std::forward<F>(fn)]() mutable {
        try {
            if constexpr (std::is_void_v<Result>) {
                std::invoke(fn);
                promise.set_value();
            } else {
                promise.set_value(std::invoke(fn));
            }
        } catch (...) {
            promise.set_exception(std::current_exception());
        }
    });
    return future;
}

template <class T>
void ThreadPool::wait(const std::future<T>& future) {
    using namespace std::chrono_literals;

    if (on_worker_thread()) {
        while (future.wait_for(0s) == std::future_status::timeout) {
            // Nothing to help with: what we're waiting for is running on
            // another thread. Doze briefly, then look for new work again.
            if (!run_one_here()) {
                future.wait_for(100us);
            }
        }
    }
    future.wait();
}

}  // namespace ws
