#include "vm.hpp"
#include "log.hpp"
#include <xc/memory.hpp>

namespace kernel::vm {
namespace {
constexpr u64 present = 1, writable = 2, user = 4, large = 128, private_page = 512;
constexpr u64 nx = 1ull << 63, address_bits = 0x000ffffffffff000ull;
constexpr usize words = boot::physical_limit / page_size / 64;

u64 available[words];
usize first_word;
usize free_pages;
u64 supervisor;

void free_tree(u64 pa, unsigned level) {
    auto *entries = direct<u64>(pa);
    for (usize i = 0; i < (level == 4 ? 256u : 512u); ++i) {
        auto entry = entries[i];
        if (!(entry & present))
            continue;
        if (level > 1)
            free_tree(entry & address_bits, level - 1);
        else if (entry & private_page)
            release(entry & address_bits);
    }
    release(pa);
}

void protect_alias(const boot::Range range) {
    auto *level = direct<u64>(supervisor);
    for (u64 pa = range.start; pa < range.start + range.size; pa += page_size) {
        u64 va = boot::direct_base + pa;
        auto *pdpt = direct<u64>(level[(va >> 39) & 511] & address_bits);
        auto *pd = direct<u64>(pdpt[(va >> 30) & 511] & address_bits);
        auto &entry = pd[(va >> 21) & 511];
        if (entry & large) {
            auto page = allocate();
            if (!page)
                panic("cannot split kernel mapping");
            auto *pt = direct<u64>(page);
            auto start = align_down(pa, 2 << 20);
            for (usize i = 0; i < 512; ++i)
                pt[i] = (start + i * page_size) | present | writable | nx;
            entry = page | present | writable;
        }
        direct<u64>(entry & address_bits)[(va >> 12) & 511] &= ~writable;
    }
}
} // namespace

void initialize(const boot::Info &info) {
    first_word = words;
    for (u32 i = 0; i < info.count; ++i) {
        const auto &r = info.usable[i];
        for (u64 pa = r.start; pa < r.start + r.size; pa += page_size)
            release(pa);
    }
    supervisor = allocate();
    if (!supervisor)
        panic("no memory for kernel root");
    memcpy(direct<u64>(supervisor) + 256, direct<u64>(info.page_table) + 256, 2048);
    protect_alias(info.kernel);
    protect_alias(info.archive);
    log("xCore: free frames=");
    hex(free_count());
    log("\n");
}

u64 kernel_root() {
    return supervisor;
}

usize free_count() {
    return free_pages;
}

u64 allocate() {
    if (!free_pages)
        return 0;
    while (first_word < words && !available[first_word])
        ++first_word;
    if (first_word == words)
        panic("frame accounting");
    auto &word = available[first_word];
    const auto pa = (first_word * 64 + __builtin_ctzll(word)) * page_size;
    word &= word - 1;
    --free_pages;
    memset(direct(pa), 0, page_size);
    return pa;
}

void release(u64 pa) {
    if (!pa || pa % page_size || pa >= boot::physical_limit)
        panic("bad frame");
    const auto index = pa / page_size;
    auto &word = available[index / 64];
    const auto bit = 1ull << (index % 64);
    if (word & bit)
        panic("double frame release");
    word |= bit;
    first_word = min(first_word, index / 64);
    ++free_pages;
}

bool Space::create() {
    table_ = allocate();
    if (!table_)
        return false;
    memcpy(direct<u64>(table_) + 256, direct<u64>(supervisor) + 256, 2048);
    return true;
}

void Space::destroy() {
    if (table_)
        free_tree(table_, 4);
    table_ = 0;
}

u64 *Space::walk(u64 va, bool create) const {
    if (va < user_min || va >= user_end || !table_)
        return nullptr;
    auto *page = direct<u64>(table_);
    for (int shift = 39; shift >= 21; shift -= 9) {
        auto &entry = page[(va >> shift) & 511];
        if (!(entry & present)) {
            if (!create)
                return nullptr;
            auto p = allocate();
            if (!p)
                return nullptr;
            entry = p | present | writable | user;
        }
        page = direct<u64>(entry & address_bits);
    }
    return &page[(va >> 12) & 511];
}

bool Space::map(u64 va, u64 pa, u64 permissions, bool owned) {
    if (!pa || (va | pa) % page_size || (permissions & write && permissions & execute))
        return false;
    auto *entry = walk(va, true);
    if (!entry) {
        if (va >= user_min && va < user_end && table_) {
            synchronize(table_);
            prune(va);
        }
        return false;
    }
    if (*entry & present)
        return false;
    *entry = pa | user | present | (owned ? private_page : 0) |
             (permissions & write ? writable : 0) | (permissions & execute ? 0 : nx);
    return true;
}

bool Space::fresh(u64 va, usize pages, u64 permissions) {
    for (usize i = 0; i < pages; ++i) {
        const auto pa = allocate();
        if (!pa || !map(va + i * page_size, pa, permissions, true)) {
            if (pa)
                release(pa);
            unmap(va, i);
            return false;
        }
    }
    return true;
}

void Space::prune(u64 va) {
    auto *table = direct<u64>(table_);
    u64 *parents[3];
    unsigned depth = 0;
    for (int shift = 39; shift >= 21; shift -= 9) {
        auto &entry = table[(va >> shift) & 511];
        if (!(entry & present))
            break;
        parents[depth++] = &entry;
        table = direct<u64>(entry & address_bits);
    }
    while (depth) {
        auto &entry = *parents[--depth];
        const u64 pa = entry & address_bits;
        auto *page = direct<u64>(pa);
        for (usize i = 0; i < 512; ++i)
            if (page[i])
                return;
        entry = 0;
        release(pa);
    }
}

void Space::unmap(u64 va, usize pages) {
    if (!pages)
        return;
    // Other processors leave this address space before a translation or
    // frame can be recycled. They cannot re-enter while the core lock is held.
    synchronize(table_);
    for (usize i = 0; i < pages; ++i) {
        auto target = va + i * page_size;
        auto *entry = walk(target, false);
        if (!entry || !(*entry & present))
            continue;
        if (*entry & private_page)
            release(*entry & address_bits);
        *entry = 0;
        if (i + 1 == pages || (target + page_size) % (2 << 20) == 0)
            prune(target);
    }
}

u64 Space::physical(u64 va, u64 permissions) const {
    auto *entry = walk(va, false);
    if (!entry || !(*entry & present) || !(*entry & user) ||
        (permissions & write && !(*entry & writable)) || (permissions & execute && (*entry & nx)))
        return 0;
    return (*entry & address_bits) | (va & (page_size - 1));
}

bool Space::load(const elf::Image &image) {
    return image.load([&](const elf::Segment &s, const u8 *data) {
        u64 permissions = ((s.flags & elf::Segment::write) ? write : read) |
                          ((s.flags & elf::Segment::exec) ? execute : read);
        if (!fresh(s.vaddr, align_up(s.memsz) / page_size, permissions))
            return false;
        for (usize off = 0; off < s.filesz; off += page_size)
            memcpy(direct(physical(s.vaddr + off)), data + off, min(page_size, s.filesz - off));
        return true;
    });
}

bool Space::copy_from(void *output, u64 address, usize length) const {
    if (address >= user_end || length > user_end - address)
        return false;
    for (usize off = 0; off < length;) {
        u64 pa = physical(address + off);
        if (!pa)
            return false;
        auto n = min(length - off, page_size - pa % page_size);
        memcpy(static_cast<u8 *>(output) + off, direct(pa), n);
        off += n;
    }
    return true;
}

bool Space::copy_to(u64 address, const void *input, usize length) const {
    if (address >= user_end || length > user_end - address)
        return false;
    for (usize off = 0; off < length;) {
        u64 pa = physical(address + off, write);
        if (!pa)
            return false;
        auto n = min(length - off, page_size - pa % page_size);
        memcpy(direct(pa), static_cast<const u8 *>(input) + off, n);
        off += n;
    }
    return true;
}
} // namespace kernel::vm
