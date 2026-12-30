#pragma once
#include <xc/syscall.hpp>

namespace xc {
class UniqueHandle {
    Handle handle_{};

  public:
    UniqueHandle() = default;

    explicit UniqueHandle(Handle handle) : handle_(handle) {}

    UniqueHandle(const UniqueHandle &) = delete ("move the handle or grant a separate capability");
    UniqueHandle &
    operator=(const UniqueHandle &) = delete ("move the handle or grant a separate capability");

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

[[nodiscard]] inline Result<UniqueHandle> create_memory(usize pages) {
    return decode_value(detail::invoke(abi::Call::create_memory, pages)).transform([](u64 value) {
        return UniqueHandle{Handle{u32(value)}};
    });
}

[[nodiscard]] inline Result<abi::HandleInfo> inspect(Handle handle) {
    abi::HandleInfo info{};
    auto rc = detail::invoke(abi::Call::describe_handle, handle.value, detail::address(&info));
    if (rc < 0)
        return std::unexpected(Status(rc));
    return info;
}

[[nodiscard]] inline Result<UniqueHandle> claim(const abi::Resource &resource) {
    const auto rc =
        detail::invoke(abi::Call::claim, environment().authority.value, detail::address(&resource));
    return decode_value(rc).transform([](u64 value) { return UniqueHandle{Handle{u32(value)}}; });
}

inline Status enable_io(Handle handle) {
    return as_status(detail::invoke(abi::Call::enable_io, handle.value));
}

inline Status acknowledge(Handle handle) {
    return as_status(detail::invoke(abi::Call::interrupt_ack, handle.value));
}

[[nodiscard]] inline Result<u64> map_range(const abi::MapRequest &request) {
    auto rc = detail::invoke(abi::Call::map, detail::address(&request));
    return decode_value(rc);
}

inline Status unmap_range(u64 address, u64 length) {
    return as_status(detail::invoke(abi::Call::unmap, address, length));
}

inline Status protect_range(u64 address, u64 length, Access access) {
    return as_status(detail::invoke(abi::Call::protect, address, length, u32(access)));
}

// Permanently reduce the maximum access of the current mapping.
inline Status seal_range(u64 address, u64 length, Access access) {
    return as_status(detail::invoke(abi::Call::seal, address, length, u32(access)));
}

class Mapping {
    u64 base_{}, size_{};

    Mapping(u64 base, u64 size) : base_(base), size_(size) {}

  public:
    Mapping() = default;
    Mapping(const Mapping &) = delete ("move the mapping or create an explicit snapshot");
    Mapping &
    operator=(const Mapping &) = delete ("move the mapping or create an explicit snapshot");

    Mapping(Mapping &&other) noexcept : base_(other.release()), size_(other.size_) {}

    Mapping &operator=(Mapping &&other) noexcept {
        if (this != &other) {
            reset();
            base_ = other.release();
            size_ = other.size_;
        }
        return *this;
    }

    ~Mapping() { reset(); }

    [[nodiscard]] static Result<Mapping> create(abi::MapRequest request) {
        if (request.memory && !request.length) {
            const auto size = detail::invoke(abi::Call::memory_size, request.memory.value);
            if (size < 0)
                return std::unexpected(as_status(size));
            if (request.offset >= u64(size))
                return std::unexpected(Status::invalid);
            request.length = u64(size) - request.offset;
        }
        return map_range(request).transform(
            [&](u64 address) { return Mapping(address, request.length); });
    }

    [[nodiscard]] static Result<Mapping> map(Handle handle, bool writable = false) {
        if (!handle)
            return std::unexpected(Status::denied);
        return create({.memory = handle, .access = writable ? Access::read_write : Access::read});
    }

    [[nodiscard]] static Result<Mapping> allocate(usize pages) {
        if (pages > ~usize{} / page_size)
            return std::unexpected(Status::invalid);
        return create({.length = pages * page_size});
    }

    [[nodiscard]] Result<Mapping> snapshot() const {
        auto rc = detail::invoke(abi::Call::snapshot, base_, size_);
        return decode_value(rc).transform([this](u64 address) { return Mapping(address, size_); });
    }

    [[nodiscard]] Status protect(Access access) const {
        return protect_range(base_, size_, access);
    }

    explicit operator bool() const { return base_ != 0; }

    u64 address() const { return base_; }

    u64 size() const { return base_ ? size_ : 0; }

    template <class T = u8> T *data() const { return reinterpret_cast<T *>(base_); }

    u64 release() {
        u64 old = base_;
        base_ = 0;
        return old;
    }

    void reset() {
        if (base_)
            unmap_range(release(), size_);
    }
};
} // namespace xc
