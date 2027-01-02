#pragma once
#include "../../protocol/block.hpp"
#include "../../protocol/startup.hpp"
#include <xc/memory.hpp>
#include <xc/result.hpp>
#include <bit>
#include <new>

namespace virtio {
using namespace services;

struct Disk {
    u64 sectors{};
    u32 batch{page_size / block::sector_bytes};
    u64 flags{};
    u64 first{}; // Physical LBA for logical sector zero. Never exported.

    [[nodiscard]] constexpr Message info() const {
        return {0, 0, {sectors, block::sector_bytes, batch, flags}, {}};
    }

    [[nodiscard]] constexpr Status check(u32 badge, const Message &message, bool has_buffer) const {
        if (badge != u32(Badge::block))
            return Status::denied;
        const auto op = BlockOp(message.op);
        const auto &[start, count, offset, reserved] = message.args;
        if (message.length || reserved)
            return Status::invalid;
        if (op == BlockOp::info || op == BlockOp::flush) {
            if (has_buffer || start || count || offset)
                return Status::invalid;
            return op == BlockOp::flush && !(flags & block::flush) ? Status::unsupported
                                                                   : Status::ok;
        }
        if (op != BlockOp::read && op != BlockOp::write)
            return Status::unsupported;
        if (op == BlockOp::write && (flags & block::read_only))
            return Status::read_only;
        if (!has_buffer || !count || count > batch || start >= sectors || count > sectors - start ||
            offset > ~u64{} - count * block::sector_bytes)
            return Status::invalid;
        return Status::ok;
    }
};

// The largest power-of-two split ring fitting one page including headers.
// Reserve a three-descriptor chain per active request and one private data
// page per chain. Neither client grants nor CPU bookkeeping are DMA targets.
inline constexpr u16 entries = 64;
inline constexpr u16 slots = entries / 3;

constexpr u16 queue_size(u16 offered) {
    return offered >= 4 && std::has_single_bit(offered) ? min(entries, offered) : 0;
}

struct Descriptor {
    u64 address;
    u32 length;
    u16 flags, next;
};

struct Command {
    u32 type, reserved;
    u64 sector;
    u8 status;
};

struct Used {
    u32 id, length;
};

struct QueuePage {
    Descriptor table[entries];

    struct {
        u16 flags, index, ring[entries], used_event;
    } available;

    struct {
        u16 flags, index;
        Used ring[entries];
        u16 available_event;
    } used;

    Command commands[slots];
};

static_assert(sizeof(Descriptor) == 16 && offsetof(Command, status) == 16 && sizeof(Used) == 8);
static_assert(sizeof(QueuePage) <= page_size && 2 * sizeof(QueuePage) > page_size);

struct Completion {
    u32 slot;
    Status status;
};

class Queue {
    QueuePage &page_;
    u8 *memory_;
    u64 dma_;
    u16 size_, posted_{}, seen_{};
    u32 active_{};
    u32 expected_[slots]{};

  public:
    // size is a validated queue_size(). The region holds 1 + size/3 pages.
    Queue(u8 *memory, u64 dma, u16 size)
        : page_(*::new (memory) QueuePage{}), memory_(memory), dma_(dma), size_(size) {}

    u32 active() const { return active_; }

    bool full() const { return active_ == low_bits(size_ / 3); }

    u8 *data(u32 slot) const { return memory_ + (slot + 1) * page_size; }

    [[nodiscard]] Result<u32> post(BlockOp op, u64 sector, u32 bytes, const u8 *source = nullptr) {
        if (full())
            return std::unexpected(Status::busy);
        const bool flush = op == BlockOp::flush;
        const bool read = op == BlockOp::read;
        if (flush ? (bytes || sector)
                  : (!bytes || bytes > page_size || (!read && (op != BlockOp::write || !source))))
            return std::unexpected(Status::invalid);
        const u32 slot = std::countr_one(active_);
        const u16 head = 3 * slot;
        const auto address = dma_ + offsetof(QueuePage, commands) + slot * sizeof(Command);
        auto &cmd = page_.commands[slot];
        cmd = {flush ? 4u : read ? 0u : 1u, 0, sector, 0xff};
        auto *chain = page_.table + head;
        constexpr u16 next = 1, writable = 2;
        chain[0] = {address, offsetof(Command, status), next, u16(head + (flush ? 2 : 1))};
        if (!flush) {
            if (!read)
                memcpy(data(slot), source, bytes);
            chain[1] = {dma_ + (slot + 1) * page_size, bytes, u16(next | (read ? writable : 0)),
                        u16(head + 2)};
        }
        chain[2] = {address + offsetof(Command, status), 1, writable, 0};
        expected_[slot] = read ? bytes + 1 : 1;
        active_ |= 1u << slot;
        page_.available.ring[posted_ % size_] = head;
        // Coherent x86 DMA. This publication precedes the UC MMIO doorbell.
        __atomic_store_n(&page_.available.index, ++posted_, __ATOMIC_RELEASE);
        return slot;
    }

    // The caller consumes the data before submitting another command. Never
    // trust a device-supplied address, ID, length or producer distance.
    [[nodiscard]] Result<Completion> take() {
        const auto producer = __atomic_load_n(&page_.used.index, __ATOMIC_ACQUIRE);
        if (producer == seen_)
            return std::unexpected(Status::busy);
        if (u16(producer - seen_) > std::popcount(active_))
            return std::unexpected(Status::fault);
        const auto &entry = page_.used.ring[seen_ % size_];
        const auto head = __atomic_load_n(&entry.id, __ATOMIC_RELAXED);
        const auto length = __atomic_load_n(&entry.length, __ATOMIC_RELAXED);
        const auto slot = head / 3;
        if (slot >= slots || head % 3 || !(active_ & (1u << slot)))
            return std::unexpected(Status::fault);
        const auto code = __atomic_load_n(&page_.commands[slot].status, __ATOMIC_RELAXED);
        if (code > 2 || !length || length > expected_[slot] || (!code && length != expected_[slot]))
            return std::unexpected(Status::fault);
        ++seen_;
        active_ &= ~(1u << slot);
        return Completion{slot, code == 0   ? Status::ok
                                : code == 1 ? Status::fault
                                            : Status::unsupported};
    }
};
} // namespace virtio
