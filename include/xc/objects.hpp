#pragma once
#include <xc/syscall.hpp>
#include <xc/ownership.hpp>

namespace xc {
namespace detail {
inline void close_handle(Handle handle) noexcept {
    (void)invoke(abi::Call::close, handle.value);
}
} // namespace detail

using UniqueHandle = UniqueResource<Handle, detail::close_handle>;

// One private receive endpoint per process. A child inherits a send-only
// handle. Closing the listener resolves pending calls with peer_closed.
[[nodiscard]] inline Result<UniqueHandle> create_channel() {
    return decode_value(detail::invoke(abi::Call::make_port, 1, 0)).transform([](u64 value) {
        return UniqueHandle{Handle{value}};
    });
}

// Managed endpoints belong to the supervisor.
[[nodiscard]] inline Result<UniqueHandle> create_port(bool listen = false) {
    if (!environment().authority)
        return std::unexpected(Status::denied);
    return decode_value(detail::invoke(abi::Call::make_port, listen, environment().authority.value))
        .transform([](u64 value) { return UniqueHandle{Handle{value}}; });
}

[[nodiscard]] inline Result<Subject> current_subject() {
    return decode_value(detail::invoke(abi::Call::current_subject)).transform([](u64 id) {
        return Subject{id};
    });
}

[[nodiscard]] inline Result<Subject> request_subject(abi::ReplyToken token) {
    return decode_value(detail::invoke(abi::Call::request_subject, token.origin, token.value))
        .transform([](u64 id) { return Subject{id}; });
}

// Publish the immutable record before switching the consenting sender.
// A later reservation on this authority invalidates the previous one.
[[nodiscard]] inline Result<Subject> reserve_subject(Handle authority) {
    return decode_value(detail::invoke(abi::Call::reserve_subject, authority.value))
        .transform([](u64 id) { return Subject{id}; });
}

[[nodiscard]] inline Result<Subject> issue_subject(Handle authority, abi::ReplyToken token,
                                                   Subject expected, Subject next) {
    return decode_value(detail::invoke(abi::Call::issue_subject, authority.value, token.origin,
                                       token.value, expected.revision, next.revision, 0))
        .transform([](u64 id) { return Subject{id}; });
}

// A private slot may be bound once by the listener of the chosen port.
[[nodiscard]] inline Result<UniqueHandle> create_lease(Handle port) {
    return decode_value(detail::invoke(abi::Call::create_lease, port.value))
        .transform([](u64 value) { return UniqueHandle{Handle{value}}; });
}

// Resolve the sender's handle while the request is live. The key uses the
// entire result register. A nonzero bind_key requests the initial binding.
[[nodiscard]] inline Result<u64> lease_key(abi::ReplyToken token, Handle handle, u64 bind_key = 0) {
    auto key = token.value;
    const auto status =
        detail::invoke_registers(abi::Call::lease_key, token.origin, key, handle.value, bind_key);
    if (status < 0)
        return std::unexpected(Status(status));
    return key;
}

// A positive answer arms a coalesced lease_expired hint. Recheck on wake.
[[nodiscard]] inline Result<bool> leased(u64 key) {
    return decode_value(detail::invoke(abi::Call::leased, key)).transform([](u64 present) {
        return present != 0;
    });
}

[[nodiscard]] inline Result<UniqueHandle>
create_memory(usize pages, abi::MemoryMode mode = abi::MemoryMode::shared) {
    return decode_value(detail::invoke(abi::Call::create_memory, pages, u64(mode)))
        .transform([](u64 value) { return UniqueHandle{Handle{value}}; });
}

// At most one address space owns an exclusive region's whole mapping.
// Other handles keep its committed pages alive across owner replacement.
[[nodiscard]] inline Result<UniqueHandle> create_storage(usize pages) {
    return create_memory(pages, abi::MemoryMode::exclusive);
}

[[nodiscard]] inline Status populate_page(u64 address) {
    return as_status(detail::invoke(abi::Call::storage_page, address, u64(abi::PageOp::populate)));
}

[[nodiscard]] inline Status discard_page(u64 address) {
    return as_status(detail::invoke(abi::Call::storage_page, address, u64(abi::PageOp::discard)));
}

[[nodiscard]] inline Result<u64> next_resident(u64 address) {
    return decode_value(detail::invoke(abi::Call::storage_page, address, u64(abi::PageOp::next)));
}

[[nodiscard]] inline Result<abi::HandleInfo> inspect(Handle handle) {
    u64 attributes{}, range{};
    const auto kind =
        detail::invoke_registers(abi::Call::describe_handle, handle.value, attributes, range);
    if (kind < 0)
        return std::unexpected(Status(kind));
    return abi::HandleInfo::from_registers(Object(kind), attributes, range);
}

[[nodiscard]] inline Result<UniqueHandle> claim(const abi::Resource &resource) {
    const auto rc =
        detail::invoke(abi::Call::claim, environment().authority.value, detail::address(&resource));
    return decode_value(rc).transform([](u64 value) { return UniqueHandle{Handle{value}}; });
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

class [[nodiscard]] Mapping {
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

    [[nodiscard]] u64 release() noexcept {
        u64 old = base_;
        base_ = 0;
        return old;
    }

    [[nodiscard]] Status unmap() noexcept {
        if (!base_)
            return Status::ok;
        const auto status = unmap_range(base_, size_);
        if (status == Status::ok)
            base_ = 0;
        return status;
    }

    void reset() noexcept { (void)unmap(); }
};
} // namespace xc
