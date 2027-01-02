#include "../../user/services/block/layout.hpp"
#include "../../user/services/block/queue.hpp"
#include "partitions.hpp"
#include <iostream>
#include <stdexcept>

namespace {
using namespace virtio;

void require(bool condition, const char *reason) {
    if (!condition)
        throw std::runtime_error(reason);
}

struct Function {
    u8 bytes[256]{};

    void set(u32 offset, u32 value) { memcpy(bytes + offset, &value, sizeof(value)); }

    Function() {
        set(0, 0x1042'1af4);
        bytes[6] = 16;
        bytes[0x34] = 0x40;
        set(0x40, 0x0000'5011); // MSI-X
        set(0x50, 0x0110'6009);
        bytes[0x54] = 4;
        set(0x5c, 56);
        set(0x60, 0x0218'8009); // notification region with padding
        bytes[0x64] = 4;
        set(0x68, 0x3000);
        set(0x6c, 10);
        set(0x70, 4);
        set(0x80, 0x0410'9009);
        bytes[0x84] = 6; // reserved BAR, a supported capability follows
        set(0x90, 0x0410'0009);
        bytes[0x94] = 4;
        set(0x98, 0x2000);
        set(0x9c, 8);
    }

    Result<u32> operator()(u32 offset, u32 width) const {
        require(width <= 4 && offset <= sizeof(bytes) - width && offset % width == 0,
                "out-of-range config read");
        u32 value{};
        memcpy(&value, bytes + offset, width);
        return value;
    }
};

void transport() {
    Function pci;
    auto map = discover(pci);
    require(map && map->common.bar == 4 && map->device.offset == 0x2000 &&
                map->doorbell(2) == 0x3008 && !map->doorbell(3),
            "capability bounds or notify multiplier");
    pci.set(0x70, 0);
    map = discover(pci);
    require(map && map->doorbell(65535) == 0x3000, "shared doorbell");
    pci.set(0x70, 0x8000'0000);
    map = discover(pci);
    require(map && !map->doorbell(2), "notification offset overflow");
    pci.set(0x70, 3);
    require(!discover(pci), "invalid notification multiplier");
    pci = {};
    pci.bytes[0x91] = 0x40;
    require(!discover(pci), "cyclic capability chain");
    pci.bytes[0x91] = 0xfc;
    pci.set(0xfc, 0x0510'0009);
    require(discover(pci).has_value(), "unknown capability skipped");
    pci.bytes[0x91] = 0;
    pci.bytes[0x62] = 16;
    require(!discover(pci), "short notification capability");
    pci = {};
    pci.set(0x5c, 55);
    require(!discover(pci), "truncated common registers");
    pci = {};
    pci.set(0, 0x1041'1af4);
    require(!discover(pci), "wrong function");
}

void ranges() {
    Disk disk{.sectors = 100, .flags = block::flush};
    constexpr auto badge = u32(Badge::block);
    for (auto ordinary : {0u, u32(Badge::control), u32(Badge::lifecycle)}) {
        require(disk.check(ordinary, message(BlockOp::info), false) == Status::denied &&
                    disk.check(ordinary, block::transfer(BlockOp::write, 0, 1), true) ==
                        Status::denied,
                "raw access requires the disk badge");
    }
    const auto info = disk.info();
    require(info.args[0] == 100 && info.args[1] == 512 && info.args[2] == 8 &&
                info.args[3] == block::flush,
            "disk metadata");
    const auto last = block::transfer(BlockOp::read, 92, 8, 4095);
    require(disk.check(badge, last, true) == Status::ok &&
                disk.check(badge, last, false) == Status::invalid,
            "grant and inclusive final sector");
    for (auto transfer :
         {block::transfer(BlockOp::read, 93, 8), block::transfer(BlockOp::read, ~u64{}, 2),
          block::transfer(BlockOp::read, 0, 0), block::transfer(BlockOp::write, 0, 9),
          block::transfer(BlockOp::read, 0, 1, ~u64{} - 1)})
        require(disk.check(badge, transfer, true) == Status::invalid, "transfer bounds");
    disk.flags = block::read_only;
    require(disk.check(badge, block::transfer(BlockOp::write, 0, 1), true) == Status::read_only &&
                disk.check(badge, message(BlockOp::flush), false) == Status::unsupported &&
                disk.check(badge, message(BlockOp::info), true) == Status::invalid,
            "device policy");
}

void progress() {
    require(queue_size(256) == entries && queue_size(4) == 4 && !queue_size(2) && !queue_size(6),
            "queue negotiation");
    constexpr u64 dma = 0x1234'0000'0000;
    alignas(page_size) u8 memory[page_size * 3];
    Queue queue(memory, dma, 8);
    auto &page = *reinterpret_cast<QueuePage *>(memory);
    u8 source[512]{42};
    require(queue.post(BlockOp::write, 17, 512, source) == 0 &&
                queue.post(BlockOp::read, 19, 1024) == 1 &&
                queue.post(BlockOp::flush, 0, 0) == std::unexpected(Status::busy),
            "concurrent admission and backpressure");
    source[0] = 0;
    require(queue.data(0)[0] == 42 && page.available.index == 2 && page.available.ring[1] == 3 &&
                page.table[0].address == dma + offsetof(QueuePage, commands) &&
                page.table[0].length == 16 && page.commands[0].sector == 17 &&
                page.commands[0].type == 1 && page.commands[1].type == 0 &&
                page.table[1].flags == 1 && page.table[1].address == dma + page_size &&
                page.table[4].flags == 3 && page.table[4].length == 1024 &&
                page.table[5].flags == 2 && page.table[5].address == page.table[3].address + 16,
            "chain layout and write snapshot");
    page.commands[1].status = 0;
    page.commands[0].status = 1;
    page.used.ring[0] = {3, 1025};
    page.used.ring[1] = {0, 1};
    page.used.index = 2;
    auto done = queue.take();
    require(done && done->slot == 1 && done->status == Status::ok, "out-of-order completion");
    done = queue.take();
    require(done && done->slot == 0 && done->status == Status::fault && !queue.active() &&
                queue.take() == std::unexpected(Status::busy),
            "I/O error is local to its command");
    for (unsigned i = 2; i < 65538; ++i) {
        require(queue.post(BlockOp::flush, 0, 0) == 0 && page.commands[0].type == 4 &&
                    page.commands[0].sector == 0 && page.table[0].next == 2 &&
                    page.available.index == u16(i + 1) && page.available.ring[i % 8] == 0,
                "flush coordinates across wrap");
        page.commands[0].status = 2;
        page.used.ring[i % 8] = {0, 1};
        page.used.index = u16(i + 1);
        done = queue.take();
        require(done && done->status == Status::unsupported, "completion index wrap");
    }
}

void malformed() {
    alignas(page_size) u8 memory[page_size * (slots + 1)];
    Queue queue(memory, 0, entries);
    auto &page = *reinterpret_cast<QueuePage *>(memory);
    require(queue.post(BlockOp::read, 0, 512) == 0, "read submission");
    page.commands[0].status = 0;
    page.used.index = 1;
    for (auto completion :
         {Used{1, 513}, Used{3, 513}, Used{~u32{}, 513}, Used{0, 1}, Used{0, 514}, Used{0, 0}}) {
        page.used.ring[0] = completion;
        require(queue.take() == std::unexpected(Status::fault), "untrusted completion");
    }
    page.used.ring[0] = {0, 513};
    page.commands[0].status = 0xff;
    require(queue.take() == std::unexpected(Status::fault), "missing status write");
    page.commands[0].status = 0;
    page.used.index = 2;
    require(queue.take() == std::unexpected(Status::fault), "impossible producer distance");
    for (unsigned i = 1; i < slots; ++i)
        require(queue.post(BlockOp::read, i, 512) == i, "full-size ring");
    page.used.ring[1] = {0, 513};
    require(queue.full() && queue.take() && queue.take() == std::unexpected(Status::fault),
            "duplicate descriptor completion");
}
} // namespace

int main() try {
    transport();
    partition_tests::run();
    ranges();
    progress();
    malformed();
    std::cout << "virtio PCI, GPT partition, block protocol and split queue checks passed\n";
} catch (const std::exception &error) {
    std::cerr << "block check failed " << error.what() << '\n';
    return 1;
}
