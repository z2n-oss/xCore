#pragma once
#include "boot.hpp"
#include "log.hpp"
#include <xc/boot/protocol.hpp>
#include <xc/ownership.hpp>
#include <type_traits>

namespace kernel::vm {
using namespace xc;

template <class T = u8> T *direct(u64 pa) {
    return reinterpret_cast<T *>(boot::direct_base + pa);
}

// A retain must borrow an existing reference and synchronize with its
// owner. The caller of drop owns one reference exclusively. If an acquire
// sees one, all other owners have surrendered their rights to retain it.
// Only publication into the free map can make the frame reachable again.
class FrameReferences {
    u64 count_;

  public:
    void open() { __atomic_store_n(&count_, 1, __ATOMIC_RELAXED); }

    void retain() {
        const auto before = __atomic_fetch_add(&count_, 1, __ATOMIC_RELAXED);
        if (!before || before == ~u64{})
            panic("frame reference overflow");
    }

    bool unique() const { return __atomic_load_n(&count_, __ATOMIC_ACQUIRE) == 1; }

    [[nodiscard]] bool drop() {
        if (unique()) {
            __atomic_store_n(&count_, 0, __ATOMIC_RELAXED);
            return true;
        }
        const auto before = __atomic_fetch_sub(&count_, 1, __ATOMIC_ACQ_REL);
        if (!before)
            panic("frame reference underflow");
        return before == 1;
    }
};

static_assert(sizeof(FrameReferences) == sizeof(u64) &&
              std::is_trivially_copyable_v<FrameReferences> &&
              std::is_trivially_default_constructible_v<FrameReferences>);

void initialize(const boot::Info &info);
void initialize_frame_arenas(unsigned count);
u64 kernel_root();
u64 allocate();
u64 duplicate(u64 source);
void retain(u64 pa);
bool unique(u64 pa);
void release(u64 pa);
using OwnedFrame = UniqueResource<u64, release>;

// The caller owns each reference up to add(). A full batch can return
// pages immediately, so a translation retirement must first prove that
// no target CPU can still use them.
class [[nodiscard]] FrameBatch {
  public:
    static constexpr unsigned chunk = 64;
    static constexpr unsigned capacity = chunk + 6;

  private:
    u64 frames_[capacity];
    unsigned count_{};
    void flush();

  public:
    FrameBatch() = default;
    FrameBatch(const FrameBatch &) = delete;
    FrameBatch &operator=(const FrameBatch &) = delete;

    ~FrameBatch() {
        if (count_)
            flush();
    }

    // The last six slots let a short unmap retain detached ancestors
    // without flushing before its remote acknowledgments arrive.
    [[nodiscard]] bool try_defer(u64 pa) {
        if (count_ == capacity)
            return false;
        frames_[count_++] = pa;
        return true;
    }

    // Resume ordinary streaming after the deferred buffer fills. Return
    // a whole allocator word and carry the detached tail only once.
    void spill() {
        if (count_ != capacity)
            panic("partial retirement spill");
        count_ = chunk;
        flush();
        for (unsigned i = chunk; i < capacity; ++i)
            frames_[count_++] = frames_[i];
    }

    void add(u64 pa) {
        if (count_ >= chunk)
            flush();
        frames_[count_++] = pa;
    }
};

usize free_count();
bool under_pressure();

// Pair allocation and release in one source. Shared page trees also
// use this source for deferred returns during translation retirement.
struct DataFrames {
    using Batch = FrameBatch;
    static constexpr auto allocate = vm::allocate;
    static constexpr auto release = vm::release;

    static u64 *data(u64 pa) { return direct<u64>(pa); }
};
} // namespace kernel::vm
