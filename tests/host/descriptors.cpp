#include "../../libc/src/io/descriptor.hpp"
#include "../../libc/src/io/index.hpp"
#include "client/file_io.hpp"
#include "client/files.hpp"
#include <cstdlib>
#include <iostream>
#include <stdexcept>

namespace {
int budget = -1;
int nodes{};

void check(bool ok, const char *what) {
    if (!ok)
        throw std::runtime_error(what);
}

void cursors() {
    using namespace xc::libc::io;
    CursorPool pool;
    CursorPool::Page full, partial, fresh;
    CursorPool::Slot slots[Cursors::count];
    pool.attach(full);
    for (unsigned i = 0; i < Cursors::count; ++i) {
        slots[i] = pool.take();
        check(slots[i].index == i && slots[i].page == &full, "duplicate cursor");
    }
    check(!pool.available(), "full cursor page remained available");
    pool.attach(partial);
    const auto saved = pool.take();
    check(!pool.drop(slots[64]) && pool.take().index == 64, "lost a cursor vacancy");
    pool.inherited();
    check(!pool.available() && !pool.drop(slots[0]) && !pool.available(), "reused inherited slot");
    pool.attach(fresh);
    const auto current = pool.take();
    check(pool.drop(saved) && current.page == &fresh, "retired slot displaced fresh page");
    for (unsigned i = 1; i < Cursors::count; ++i)
        check(pool.drop(slots[i]) == (i + 1 == Cursors::count), "shared page retired early");
    check(pool.available() && pool.drop(current) && !pool.available(), "cursor page leaked");
}

void replies() {
    using namespace services;
    constexpr auto create_only = fs::create | fs::writable;
    static_assert(fs::mode(fs::with_mode(create_only, 0), 0644) == 0);
    static_assert(fs::mode(create_only, 0644) == 0644);
    static_assert(fs::valid_open(fs::with_mode(create_only, 0600)));
    static_assert(!fs::valid_open(create_only | (1ull << 16)) &&
                  !fs::valid_open(fs::with_mode(fs::readable, 0700)) &&
                  !fs::valid_open(fs::with_mode(create_only, 0700) | (1ull << 63)));
    Message attributes{};
    fs::describe(attributes, {.inode = 57, .size = 4097, .uid = 9, .mode = 0100660});
    auto node = fs::decode_attributes(attributes);
    check(node && node->uid == 9 && node->mode == 0100660, "metadata roundtrip");
    ++attributes.args[1];
    check(!fs::decode_attributes(attributes), "mismatched size");
    char out[2]{};
    fs::TransferCall read(FileOp::read_at, out, 2, 77);
    check(read.encode(Handle{9}) == Status::ok && read.call.args[0] == 9 && read.call.args[1] == 77,
          "binary request");
    Message response{};
    response.length = response.args[0] = 3;
    check(!read.decode(response), "oversized response");
    response.args[0] = 2;
    check(!read.decode(response), "inconsistent response");
    response.length = 2;
    response.text[1] = 'x';
    const auto bytes = read.decode(response);
    check(bytes && bytes->count == 2 && bytes->offset == 77 && !out[0] && out[1] == 'x',
          "short binary response");
    fs::TransferCall append(FileOp::append_at, out, 2, 0);
    response.length = 0;
    response.args[1] = INT64_MAX;
    check(!append.decode(response), "overflowed append position");
}
} // namespace

namespace xc {
void *allocate_bytes(usize size, usize alignment) {
    check(alignment <= alignof(max_align_t), "unexpected node alignment");
    if (!budget)
        return nullptr;
    if (budget > 0)
        --budget;
    auto *storage = std::malloc(size);
    if (storage)
        ++nodes;
    return storage;
}

void free_bytes(void *storage) {
    --nodes;
    std::free(storage);
}
} // namespace xc

int main() try {
    using namespace xc::libc::io;
    cursors();
    replies();
    Description in{0}, out{1};
    Index table(&in, &out, &out);
    check(table.get(-1) == nullptr && table.available() == 3, "initial slots");

    // Fail at each allocation on a sparse path. A partial branch must
    // not leak storage, hide a low slot or damage an existing alias.
    for (int cap = 0; cap < 32; ++cap) {
        budget = cap;
        if (table.put(INT32_MAX, &out, true))
            break;
        check(!nodes && !table.get(INT32_MAX) && table.get(1) == &out && table.available() == 3,
              "growth rollback");
    }
    budget = -1;
    check(table.get(INT32_MAX) == &out && table.cloexec(INT32_MAX), "sparse slot");
    table.cloexec(INT32_MAX, false);
    check(!table.cloexec(INT32_MAX), "descriptor flags");

    constexpr int end = 8193;
    for (int i = 3; i < end; ++i) {
        check(table.available() == i && table.put(i, nullptr, false) && table.reserved(i) &&
                  !table.get(i),
              "reservation");
        table.publish(i, &in);
    }
    check(table.available() == end && table.get(INT32_MAX) == &out, "dense growth");
    table.erase(INT32_MAX);
    for (int i = end; i-- > 0;) {
        check(table.get(i) == (i == 1 || i == 2 ? &out : &in) && !table.reserved(i),
              "entry survived compaction");
        table.erase(i);
        check(table.available() == i && !table.get(i), "lowest vacancy");
    }
    check(!nodes && table.put(0, &out, false) && table.get(0) == &out, "empty high water");
    std::cout << "descriptor reservations, sparse growth and allocation rollback passed\n";
    return 0;
} catch (const std::exception &error) {
    std::cerr << "descriptor index failed: " << error.what() << '\n';
    return 1;
}
