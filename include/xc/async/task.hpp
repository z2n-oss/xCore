#pragma once
#include "binding.hpp"
#include <xc/memory.hpp>
#include <xc/result.hpp>
#include <bit>
#include <coroutine>
#include <new>
#include <utility>

namespace xc::async {
namespace detail {
struct Frame {
    std::coroutine_handle<> handle;
    Frame *next{}, *parent{}, *cancel_peer{};
    unsigned waiting{};
    bool started{}, stopped{};

    bool cancelled() const {
        for (auto *p = this; p; p = p->parent)
            if (p->stopped)
                return true;
        return false;
    }
};

// One thread owns every link from construction to the final suspension.
// All frames live within the binding. A child always dies before its parent.
struct Context {
    u8 *base;
    usize stride;
    u64 free;
    Frame *first{}, *last{};
    // Cancellation is an immediate wake for blocked descendants.
    u64 wake{forever};

    void stop(Frame &frame) {
        frame.stopped = true;
        wake = 0;
    }

    static constexpr usize alignment = 64;

    void *acquire(usize bytes, usize align) noexcept {
        if (!free || bytes > stride || align > alignment)
            return nullptr;
        const auto index = std::countr_zero(free);
        free &= free - 1;
        return base + index * stride;
    }

    void release(void *address) noexcept {
        const auto offset = static_cast<u8 *>(address) - base;
        free |= u64{1} << (offset / stride);
    }

    void push(Frame &task) {
        if (last)
            last->next = &task;
        else
            first = &task;
        last = &task;
    }

    void start(Frame &task, Frame &parent) {
        ++parent.waiting;
        task.parent = &parent;
        push(task);
    }

    // Only the driver resumes a frame. Joining an arbitrarily deep tree
    // does not consume a corresponding chain of native stack frames.
    void step() {
        auto &task = *first;
        first = std::exchange(task.next, nullptr);
        if (!first)
            last = nullptr;
        if (task.started || !task.cancelled()) {
            task.started = true;
            task.handle.resume();
            if (!task.handle.done())
                return;
        }
        if (task.parent) {
            if (!--task.parent->waiting)
                push(*task.parent);
            else if (task.cancel_peer)
                stop(*task.cancel_peer);
        }
    }
};

template <unsigned Slots, usize Bytes> class Binding {
    static_assert(Slots && Slots <= 64);
    static_assert(Bytes && Bytes % Context::alignment == 0);
    alignas(Context::alignment) u8 storage_[Slots * Bytes];

  public:
    Context context{storage_, Bytes, low_bits(Slots)};

    Binding() { active = &context; }

    Binding(const Binding &) = delete;
    Binding &operator=(const Binding &) = delete;

    ~Binding() {
        // A detached task would outlive its storage.
        if (context.free != low_bits(Slots) || context.first)
            __builtin_trap();
        active = nullptr;
    }
};
} // namespace detail

template <class T> class Task;
template <class Loop> class Executor;
template <class A, class B> struct Join;

template <class T> class [[nodiscard]] Task<Result<T>> {
  public:
    using Output = Result<T>;

    // std::coroutine_traits looks up this exact nested name.
    // NOLINTNEXTLINE(readability-identifier-naming)
    struct promise_type : detail::Frame {
        Output result{std::unexpected(Status::cancelled)};

        static void *operator new(usize bytes, std::align_val_t align) noexcept {
            auto *context = detail::active;
            return context ? context->acquire(bytes, usize(align)) : nullptr;
        }

        static void operator delete(void *address) noexcept { detail::active->release(address); }

        static Task get_return_object_on_allocation_failure() noexcept { return {}; }

        Task get_return_object() noexcept {
            handle = std::coroutine_handle<promise_type>::from_promise(*this);
            return Task{this};
        }

        static std::suspend_always initial_suspend() noexcept { return {}; }

        static std::suspend_always final_suspend() noexcept { return {}; }

        static void unhandled_exception() noexcept { __builtin_trap(); }

        void return_value(Output value) { result = std::move(value); }
    };

  private:
    promise_type *frame_{};
    template <class Loop> friend class Executor;
    template <class A, class B> friend struct Join;

    Task() = default;

    explicit Task(promise_type *frame) : frame_(frame) {}

    Output take() {
        if (!frame_)
            return std::unexpected(Status::no_memory);
        return std::move(frame_->result);
    }

  public:
    Task(const Task &) = delete;
    Task &operator=(const Task &) = delete;

    Task(Task &&other) noexcept : frame_(std::exchange(other.frame_, nullptr)) {}

    ~Task() {
        if (frame_)
            frame_->handle.destroy();
    }

    Task operator co_await() && { return std::move(*this); }

    bool await_ready() const { return !frame_; }

    template <class Promise> void await_suspend(std::coroutine_handle<Promise> parent) {
        detail::active->start(*frame_, parent.promise());
    }

    Output await_resume() { return take(); }
};

enum class Finish { all, first, primary };

template <class A, class B> struct [[nodiscard]] Join {
    Task<A> left;
    Task<B> right;
    Finish finish;

    // Refuse the entire group if either allocation failed.
    bool await_ready() const { return !left.frame_ || !right.frame_; }

    template <class Promise> void await_suspend(std::coroutine_handle<Promise> parent) {
        if (finish != Finish::all)
            left.frame_->cancel_peer = right.frame_;
        if (finish == Finish::first)
            right.frame_->cancel_peer = left.frame_;
        detail::active->start(*left.frame_, parent.promise());
        detail::active->start(*right.frame_, parent.promise());
    }

    std::pair<A, B> await_resume() {
        if (!left.frame_ || !right.frame_)
            return {std::unexpected(Status::no_memory), std::unexpected(Status::no_memory)};
        return {left.take(), right.take()};
    }
};

template <class A, class B>
[[nodiscard]] auto join(Task<A> left, Task<B> right, Finish finish = Finish::all) {
    return Join<A, B>{std::move(left), std::move(right), finish};
}
} // namespace xc::async
