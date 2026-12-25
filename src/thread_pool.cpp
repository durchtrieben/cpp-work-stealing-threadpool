#include "ws/thread_pool.hpp"

#include <algorithm>
#include <deque>
#include <stdexcept>

namespace ws {

namespace {

// Lets enqueue() tell a worker of this pool apart from any other thread.
thread_local const ThreadPool* current_pool = nullptr;
thread_local std::size_t current_index = 0;

}  // namespace

struct ThreadPool::WorkQueue {
    std::mutex mutex;
    std::deque<detail::Task> local;  // spawned by the owner: it pops LIFO
    std::deque<detail::Task> inbox;  // from outside: FIFO
};

std::size_t ThreadPool::default_thread_count() {
    return std::max(1u, std::thread::hardware_concurrency());
}

ThreadPool::ThreadPool(std::size_t thread_count) {
    if (thread_count == 0) {
        throw std::invalid_argument("ThreadPool needs at least one thread");
    }

    queues_.reserve(thread_count);
    for (std::size_t i = 0; i < thread_count; ++i) {
        queues_.push_back(std::make_unique<WorkQueue>());
    }

    threads_.reserve(thread_count);
    try {
        for (std::size_t i = 0; i < thread_count; ++i) {
            threads_.emplace_back(
                [this, i](std::stop_token stop) { worker_loop(stop, i); });
        }
    } catch (...) {
        // Workers only exit once the pool is closed, so the jthread
        // destructors alone would hang here.
        shutdown();
        throw;
    }
}

ThreadPool::~ThreadPool() {
    shutdown();
}

void ThreadPool::shutdown() {
    if (on_worker_thread()) {
        throw std::logic_error("ThreadPool::shutdown() called from its own worker");
    }

    std::call_once(joined_, [this] {
        state_.fetch_or(kClosed);
        for (auto& thread : threads_) {
            thread.request_stop();
        }
        for (auto& thread : threads_) {
            thread.join();
        }
    });
}

void ThreadPool::enqueue(detail::Task task) {
    const bool from_worker = on_worker_thread();

    // Count the task before publishing it, so workers can't decide the pool
    // is drained while it is on its way into a queue.
    const auto previous = state_.fetch_add(kOneTask);
    if ((previous & kClosed) != 0 && !from_worker) {
        finish_one();
        throw std::runtime_error("ThreadPool is shutting down");
    }

    const std::size_t index =
        from_worker ? current_index
                    : next_queue_.fetch_add(1, std::memory_order_relaxed) % size();
    WorkQueue& queue = *queues_[index];
    try {
        std::lock_guard lock(queue.mutex);
        (from_worker ? queue.local : queue.inbox).push_back(std::move(task));
        ++queued_;
    } catch (...) {
        finish_one();  // or shutdown() would wait for this task forever
        throw;
    }

    if (sleepers_ > 0) {
        {
            std::lock_guard lock(sleep_mutex_);
        }
        wake_.notify_one();
    }
}

detail::Task ThreadPool::take(std::size_t index) {
    if (queued_ == 0) {
        return {};  // don't touch every mutex just to find nothing
    }

    const auto pop_front = [](std::deque<detail::Task>& tasks) {
        detail::Task task = std::move(tasks.front());
        tasks.pop_front();
        return task;
    };

    {
        WorkQueue& own = *queues_[index];
        std::lock_guard lock(own.mutex);
        if (!own.local.empty()) {
            detail::Task task = std::move(own.local.back());
            own.local.pop_back();
            --queued_;
            return task;
        }
        if (!own.inbox.empty()) {
            --queued_;
            return pop_front(own.inbox);
        }
    }

    // Steal the oldest task we can find. For recursive work that tends to be
    // the biggest remaining subtree.
    for (std::size_t offset = 1; offset < size(); ++offset) {
        WorkQueue& victim = *queues_[(index + offset) % size()];
        std::lock_guard lock(victim.mutex);
        auto& tasks = victim.inbox.empty() ? victim.local : victim.inbox;
        if (!tasks.empty()) {
            --queued_;
            return pop_front(tasks);
        }
    }
    return {};
}

// noexcept: an exception from a post()ed task must terminate here, not unwind
// into whichever task happens to be helping inside wait().
bool ThreadPool::run_one(std::size_t index) noexcept {
    detail::Task task = take(index);
    if (!task) {
        return false;
    }
    task();
    // Destroy the captures first; their destructors are allowed to submit.
    task = {};
    finish_one();
    return true;
}

void ThreadPool::finish_one() {
    if (state_.fetch_sub(kOneTask) == (kClosed | kOneTask)) {
        // That was the last task of a closing pool: let everyone exit.
        {
            std::lock_guard lock(sleep_mutex_);
        }
        wake_.notify_all();
    }
}

void ThreadPool::worker_loop(std::stop_token stop, std::size_t index) {
    current_pool = this;
    current_index = index;

    while (true) {
        if (run_one(index)) {
            continue;
        }

        std::unique_lock lock(sleep_mutex_);
        ++sleepers_;
        // Why no wake-up gets lost: enqueue() bumps queued_ and then reads
        // sleepers_, we bump sleepers_ and then read queued_ (all seq_cst), so
        // at least one side sees the other. A producer that sees us locks
        // sleep_mutex_ before notifying, which it can't do until we are really
        // waiting. A stop request in the same window is handled by the
        // stop_token overload.
        const bool has_work = wake_.wait(lock, stop, [this] { return queued_ > 0; });
        if (!has_work) {
            // Stop requested, so the pool is closed, but running tasks can
            // still spawn more. Only wait like this after a stop request:
            // nothing but finish_one() would wake us, and only when closing.
            wake_.wait(lock, [this] { return queued_ > 0 || state_ == kClosed; });
        }
        --sleepers_;

        if (state_ == kClosed) {
            return;
        }
    }
}

bool ThreadPool::on_worker_thread() const {
    return current_pool == this;
}

bool ThreadPool::run_one_here() {
    return run_one(current_index);
}

}  // namespace ws
