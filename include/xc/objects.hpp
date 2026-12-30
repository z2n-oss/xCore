#pragma once
#include <xc/syscall.hpp>

namespace xc {
class UniqueHandle {
    Handle handle_{};

  public:
    UniqueHandle() = default;

    explicit UniqueHandle(Handle handle) : handle_(handle) {}

    UniqueHandle(const UniqueHandle &) = delete;
    UniqueHandle &operator=(const UniqueHandle &) = delete;

    UniqueHandle(UniqueHandle &&other) noexcept : handle_(other.release()) {}

    UniqueHandle &operator=(UniqueHandle &&other) noexcept {
        if (this != &other)
            reset(other.release());
        return *this;
    }

    ~UniqueHandle() { reset(); }

    Handle get() const { return handle_; }

    explicit operator bool() const { return bool(handle_); }

    Handle release() {
        const auto old = handle_;
        handle_ = {};
        return old;
    }

    void reset(Handle replacement = {}) {
        if (handle_)
            detail::invoke(abi::Call::close, handle_.value);
        handle_ = replacement;
    }
};

inline Result<UniqueHandle> create_memory(usize pages) {
    i64 value = detail::invoke(abi::Call::create_memory, pages);
    return {UniqueHandle{Handle{value < 0 ? 0u : u32(value)}}, as_status(value)};
}

class Mapping {
    u64 base_{};

    explicit Mapping(u64 base) : base_(base) {}

  public:
    Mapping() = default;
    Mapping(const Mapping &) = delete;
    Mapping &operator=(const Mapping &) = delete;

    Mapping(Mapping &&other) noexcept : base_(other.release()) {}

    Mapping &operator=(Mapping &&other) noexcept {
        if (this != &other) {
            reset();
            base_ = other.release();
        }
        return *this;
    }

    ~Mapping() { reset(); }

    static Result<Mapping> map(Handle handle, bool writable = false) {
        i64 value = detail::invoke(abi::Call::map, handle.value, writable);
        return {Mapping(value < 0 ? 0 : value), as_status(value)};
    }

    static Result<Mapping> allocate(usize pages) {
        auto memory = create_memory(pages);
        if (!memory)
            return {Mapping{}, memory.status};
        return map(memory.value.get(), true);
    }

    explicit operator bool() const { return base_ != 0; }

    template <class T = u8> T *data() const { return reinterpret_cast<T *>(base_); }

    u64 release() {
        u64 old = base_;
        base_ = 0;
        return old;
    }

    void reset() {
        if (base_)
            detail::invoke(abi::Call::unmap, release());
    }
};
} // namespace xc
