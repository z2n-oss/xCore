#pragma once

namespace xc {
// One nonzero, trivially copyable resource token. The deleter is part of
// the type, so an owner takes exactly the same space as its token. Keep
// this header usable by the firmware adapter without a hosted library.
template <class T, auto Dispose> class [[nodiscard]] UniqueResource {
    static_assert(__is_trivially_copyable(T));
    T token_{};

  public:
    constexpr UniqueResource() = default;

    constexpr explicit UniqueResource(T token) noexcept : token_(token) {}

    UniqueResource(const UniqueResource &) = delete ("transfer ownership with a move");
    UniqueResource &operator=(const UniqueResource &) = delete ("transfer ownership with a move");

    constexpr UniqueResource(UniqueResource &&other) noexcept : token_(other.release()) {}

    constexpr UniqueResource &operator=(UniqueResource &&other) noexcept {
        if (this != &other)
            reset(other.release());
        return *this;
    }

    constexpr ~UniqueResource() { reset(); }

    constexpr explicit operator bool() const noexcept { return bool(token_); }

    [[nodiscard]] constexpr T get() const noexcept { return token_; }

    constexpr T operator->() const noexcept
        requires requires(T t) { *t; }
    {
        return token_;
    }

    constexpr decltype(auto) operator*() const noexcept
        requires requires(T t) { *t; }
    {
        return *token_;
    }

    [[nodiscard]] constexpr T release() noexcept {
        auto old = token_;
        token_ = {};
        return old;
    }

    constexpr void reset(T next = {}) noexcept {
        if (token_ == next)
            return;
        const auto old = token_;
        token_ = next;
        if (old)
            Dispose(old);
    }
};

// Use when failure must undo a compound change to other objects. A resource
// with a stable lifetime and a named owner belongs in a type of its own.
template <class F> class [[nodiscard]] ScopeExit {
    F action_;
    bool active_ = true;

  public:
    constexpr explicit ScopeExit(F action) : action_(static_cast<F &&>(action)) {}

    ScopeExit(const ScopeExit &) = delete ("cleanup is bound to this scope");
    ScopeExit &operator=(const ScopeExit &) = delete ("cleanup is bound to this scope");

    constexpr ~ScopeExit() {
        if (active_)
            action_();
    }

    constexpr void release() noexcept { active_ = false; }
};
} // namespace xc
