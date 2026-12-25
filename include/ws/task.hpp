#pragma once

#include <memory>
#include <type_traits>
#include <utility>

namespace ws::detail {

// Stand-in for std::move_only_function, which needs C++23.
class Task {
public:
    Task() = default;

    template <class F>
    explicit Task(F&& fn)
        : impl_(std::make_unique<Impl<std::decay_t<F>>>(std::forward<F>(fn))) {}

    explicit operator bool() const { return impl_ != nullptr; }
    void operator()() { impl_->run(); }

private:
    struct Base {
        virtual ~Base() = default;
        virtual void run() = 0;
    };

    template <class F>
    struct Impl final : Base {
        template <class G>
        explicit Impl(G&& g) : fn(std::forward<G>(g)) {}
        void run() override { fn(); }
        F fn;
    };

    std::unique_ptr<Base> impl_;
};

}  // namespace ws::detail
