#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>
#include <stop_token>
#include <thread>
#include <utility>
#include <vector>

#include "ws/task.hpp"

// Baseline for the benchmarks: the obvious one-mutex, one-queue pool. It uses
// the same task type as ws::ThreadPool so that only the scheduling differs.
class SingleQueuePool {
public:
    explicit SingleQueuePool(std::size_t thread_count) {
        for (std::size_t i = 0; i < thread_count; ++i) {
            threads_.emplace_back([this](std::stop_token stop) { run(stop); });
        }
    }

    template <class F>
    void post(F&& fn) {
        {
            std::lock_guard lock(mutex_);
            tasks_.emplace_back(std::forward<F>(fn));
        }
        ready_.notify_one();
    }

private:
    void run(std::stop_token stop) {
        std::unique_lock lock(mutex_);
        while (ready_.wait(lock, stop, [this] { return !tasks_.empty(); })) {
            ws::detail::Task task = std::move(tasks_.front());
            tasks_.pop_front();
            lock.unlock();
            task();
            task = {};
            lock.lock();
        }
    }

    std::mutex mutex_;
    std::condition_variable_any ready_;
    std::deque<ws::detail::Task> tasks_;
    std::vector<std::jthread> threads_;
};
