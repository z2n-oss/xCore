#include "device.hpp"
#include "partitions.hpp"
#include "client/lifecycle.hpp"
#include "services/service_loop.hpp"

namespace {
using namespace virtio;

constexpr u64 timeout_ms = 5000;

// One command at a time during discovery, with a single absolute deadline.
// No client can submit I/O until the selected range has been validated.
class Probe {
    const Device &device_;
    Queue &queue_;
    u32 line_, batch_;
    EventLoop loop_;
    const Deadline deadline_ = Deadline::after(timeout_ms);
    Mapping scratch_;

    bool complete(u32 slot) {
        for (;;) {
            Event event{};
            if (!deadline_.remaining_ns() || loop_.wait_until(event, deadline_) != Status::ok ||
                event.kind != Kind::interrupt || event.message.args[0] != line_ ||
                !device_.healthy())
                return false;
            const auto done = queue_.take();
            if (done)
                return done->slot == slot && done->status == Status::ok;
            if (done.error() != Status::busy || !device_.arm())
                return false;
        }
    }

  public:
    Probe(const Device &device, Queue &queue, u32 line, u32 batch)
        : device_(device), queue_(queue), line_(line), batch_(batch) {}

    std::span<u8> scratch(usize bytes) {
        auto memory = Mapping::allocate(align_up(bytes) / page_size);
        if (!memory)
            return {};
        scratch_ = std::move(*memory);
        return {scratch_.data(), bytes};
    }

    bool read(u64 sector, std::span<u8> buffer) {
        if (buffer.size() % block::sector_bytes)
            return false;
        while (!buffer.empty()) {
            const auto bytes = min(buffer.size(), batch_ * block::sector_bytes);
            const auto slot = queue_.post(BlockOp::read, sector, bytes);
            if (!slot || !device_.arm() || !device_.notify() || !complete(*slot))
                return false;
            memcpy(buffer.data(), queue_.data(*slot), bytes);
            sector += bytes / block::sector_bytes;
            buffer = buffer.subspan(bytes);
        }
        return true;
    }
};

Result<Disk> volume(partitions::Mode mode, const Disk &disk, Device &device, Queue &queue,
                    u32 line) {
    Probe probe(device, queue, line, disk.batch);
    const auto range = partitions::discover(mode, disk.sectors, probe);
    if (!range)
        return std::unexpected(range.error());
    return range->bind(disk);
}

struct Pending {
    abi::ReplyToken token{};
    Deadline deadline;
    Mapping destination;
    u32 offset{}, count{};
};

class Driver {
    Device &device_;
    const Disk &disk_;
    Queue &queue_;
    Pending requests_[slots];
    abi::ReplyToken barrier_{}, opening_{};
    ServiceLoop<> loop_;

    u64 delay() const {
        u64 next = forever;
        for (auto active = queue_.active(); active; active &= active - 1)
            next = min(next, requests_[std::countr_zero(active)].deadline.absolute_ns());
        return Deadline::at_ns(next).remaining();
    }

    // A flush stabilizes writes which completed before it was submitted.
    // Drain prior work first. Keep admission closed until this flush completes.
    bool flush() {
        const auto slot = queue_.post(BlockOp::flush, 0, 0);
        if (!slot)
            return false;
        auto &pending = requests_[*slot];
        pending.token = barrier_;
        pending.deadline = Deadline::after(timeout_ms);
        pending.count = 0;
        return device_.notify();
    }

    bool request(const Event &event) {
        UniqueHandle buffer(event.memory);
        const auto &call = event.message;
        const auto token = event.token();
        const auto answer = [&](Status status, const Message &reply = {}) {
            loop_.respond(token, status, reply);
            return true;
        };
        if (const auto status = disk_.check(event.badge, call, bool(buffer)); status != Status::ok)
            return answer(status);
        const auto op = BlockOp(call.op);
        // A replacement owner must not inspect the volume while a write
        // from its predecessor is still in flight. Cancellation of that
        // owner's reply token alone cannot withdraw a device command.
        if (opening_)
            return answer(Status::busy);
        if (op == BlockOp::info) {
            if (!queue_.active())
                return answer(Status::ok, disk_.info());
            opening_ = token;
            return true;
        }
        if (barrier_)
            return answer(Status::busy);
        if (op == BlockOp::flush) {
            barrier_ = token;
            return queue_.active() || flush();
        }
        if (queue_.full())
            return answer(Status::busy);

        const auto &[sector, count, offset, reserved] = call.args;
        const auto bytes = count * block::sector_bytes;
        const auto base = align_down(offset);
        const auto within = offset - base;
        const bool read = op == BlockOp::read;
        auto mapping = Mapping::create({.length = align_up(within + bytes),
                                        .offset = base,
                                        .memory = buffer.get(),
                                        .access = read ? Access::read_write : Access::read});
        if (!mapping)
            return answer(mapping.error());
        auto slot = queue_.post(op, disk_.first + sector, bytes, mapping->data() + within);
        if (!slot)
            return answer(slot.error());
        auto &pending = requests_[*slot];
        pending.token = token;
        pending.deadline = Deadline::after(timeout_ms);
        pending.count = count;
        if (read) {
            pending.destination = std::move(*mapping);
            pending.offset = within;
        }
        return device_.notify();
    }

    bool drain() {
        for (;;) {
            const auto done = queue_.take();
            if (!done) {
                if (done.error() != Status::busy)
                    return false;
                if (queue_.active())
                    return true;
                if (barrier_)
                    return flush();
                if (opening_) {
                    loop_.respond(opening_, Status::ok, disk_.info());
                    opening_ = {};
                }
                return true;
            }
            auto &pending = requests_[done->slot];
            if (!pending.count)
                barrier_ = {};
            if (pending.destination) {
                if (done->status == Status::ok)
                    memcpy(pending.destination.data() + pending.offset, queue_.data(done->slot),
                           pending.count * block::sector_bytes);
                pending.destination.reset();
            }
            Message reply{};
            if (done->status == Status::ok)
                reply.args[0] = pending.count;
            loop_.respond(pending.token, done->status, reply);
        }
    }

  public:
    Driver(Device &device, const Disk &disk, Queue &queue)
        : device_(device), disk_(disk), queue_(queue) {}

    bool run(u32 line) {
        if (!device_.arm() || !announce_ready())
            return false;
        bool closing = false;
        while (!closing || queue_.active()) {
            Event event{};
            const auto wait = delay();
            const auto result = wait ? loop_.wait(event, wait) : Status::timeout;
            if (result == Status::timeout) {
                if (!device_.healthy() || !drain() || !delay())
                    return false;
                continue;
            }
            if (result != Status::ok)
                return false;
            if (stopping(event)) {
                closing = true;
            } else if (event.kind == Kind::interrupt) {
                // Cover completions arriving while the interrupt route is masked.
                if (event.message.args[0] != line || !device_.healthy() || !drain() ||
                    !device_.arm() || !drain())
                    return false;
            } else if (event.kind == Kind::request) {
                if (closing) {
                    UniqueHandle release(event.memory);
                    loop_.respond(event.token(), Status::cancelled);
                } else if (!request(event)) {
                    return false;
                }
            } else {
                return false;
            }
        }
        return loop_.flush() == Status::ok;
    }
};
} // namespace

int app_main(const abi::Startup &startup) {
    const auto mode = partitions::mode(startup.arguments());
    if (!mode)
        return 1;
    const auto handle = service(Slot::device);
    const auto line = pci::enable(handle);
    if (!line)
        return 1;
    const auto layout =
        discover([handle](u32 offset, u32 width) { return pci::config(handle, offset, width); });
    if (!layout)
        return 1;
    Device device(handle, *layout);
    if (!device.reset())
        return 1;
    Disk disk;
    const auto size = device.negotiate(disk);
    if (!size) {
        device.fail();
        return 1;
    }
    const u32 pages = 1 + *size / 3;
    auto memory = create_memory(pages);
    if (!memory)
        return 1;
    auto mapping = Mapping::map(memory->get(), true);
    if (!mapping)
        return 1;
    // The pin operation cannot materialize arbitrary sparse storage.
    // Fault each queue and data page in before binding this DMA window.
    for (u32 i = 0; i < pages; ++i)
        static_cast<volatile u8 *>(mapping->data())[i * page_size] = 0;
    const auto dma = pci::map_dma(handle, memory->get());
    if (!dma || (*dma & (page_size - 1)) || *dma > ~u64{} - pages * page_size)
        return 1;
    Queue queue(mapping->data(), *dma, *size);
    // Reset while the staging region is still owned. The kernel also
    // quiesces DMA before dropping its pins on forced exit or a reset error.
    ScopeExit reset{[&] {
        device.fail();
        (void)device.reset();
    }};
    if (!device.start(*dma, *size))
        return 1;
    const auto selected = volume(*mode, disk, device, queue, *line);
    if (!selected || !Driver(device, *selected, queue).run(*line))
        return 1;
    reset.release();
    return device.reset() ? 0 : 1;
}
