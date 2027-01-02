#include "descriptor.hpp"
#include "index.hpp"
#include "../error.hpp"
#include "runtime/crt.hpp"
#include <fcntl.h>
#include <stdarg.h>
#include <unistd.h>

namespace xc::libc::io {
namespace {
struct Console {
    Cursor streams[3];
    Input input;
};

static_assert(sizeof(Console) <= page_size);

// Terminals need no allocation until the first successful fork.
constinit Console initial;
constinit Console *console = &initial;
[[clang::no_destroy]] constinit Mapping shared_console;
constinit unsigned terminals = 3;
[[clang::no_destroy]] constinit Description input{.access = O_RDONLY,
                                                  .cursor = &initial.streams[0]};
[[clang::no_destroy]] constinit Description output{.access = O_WRONLY,
                                                   .cursor = &initial.streams[1]};
[[clang::no_destroy]] constinit Description diagnostic{.access = O_WRONLY,
                                                       .cursor = &initial.streams[2]};
constinit Index table{&input, &output, &diagnostic};
constinit CursorPool cursors;
constinit Mutex entries;
constinit u64 pending{};

Result<Mapping> shared_page() {
    auto object = create_memory(1);
    if (!object)
        return std::unexpected(object.error());
    return Mapping::create({.length = page_size, .memory = object->get()});
}

Result<CursorPool::Slot> take_cursor() {
    if (!cursors.available()) {
        auto memory = shared_page();
        if (!memory)
            return std::unexpected(memory.error());
        using Page = CursorPool::Page;
        auto *storage = allocate_bytes(sizeof(Page), alignof(Page));
        if (!storage)
            return std::unexpected(Status::no_memory);
        ::new (memory->data()) Cursors{};
        cursors.attach(*::new (storage) Page{std::move(*memory)});
    }
    return cursors.take();
}

void drop(Description *file) {
    if (!file || --file->references)
        return;
    if (file->terminal()) {
        if (!--terminals) {
            console = &initial;
            shared_console.reset();
        }
        return;
    }
    if (cursors.drop(file->slot)) {
        auto *page = file->slot.page;
        page->~Page();
        free_bytes(page);
    }
    file->~Description();
    free_bytes(file);
}

int duplicate(int source, int target) {
    LockGuard lock(entries);
    auto *file = table.get(source);
    if (!file)
        return fail(EBADF);
    if (target == source)
        return target;
    if (target < 0) {
        target = table.available();
        if (target < 0)
            return fail(EMFILE);
    } else if (table.reserved(target)) {
        return fail(EBUSY);
    }
    auto *old = table.get(target);
    if (!table.put(target, file, false))
        return fail(ENOMEM);
    ++file->references;
    drop(old);
    return target;
}

int descriptor_flags(int fd, int op, int flags) {
    LockGuard lock(entries);
    if (!table.get(fd))
        return fail(EBADF);
    if (op == F_GETFD)
        return table.cloexec(fd) ? FD_CLOEXEC : 0;
    if (flags & ~FD_CLOEXEC)
        return fail(EINVAL);
    table.cloexec(fd, flags & FD_CLOEXEC);
    return 0;
}
} // namespace

Input &terminal_input() {
    return console->input;
}

NameOperation::NameOperation() {
    LockGuard lock(entries);
    ++pending;
}

NameOperation::~NameOperation() {
    LockGuard lock(entries);
    --pending;
}

void release(Description *file) {
    LockGuard lock(entries);
    --pending;
    drop(file);
}

Reference acquire(int fd) {
    LockGuard lock(entries);
    auto *file = table.get(fd);
    if (file) {
        ++file->references;
        ++pending;
    }
    return Reference{file};
}

void abandon(Pending reservation) {
    LockGuard lock(entries);
    --pending;
    table.erase(reservation.fd);
    drop(reservation.file);
}

Result<Reservation> reserve(int flags, Handle port, u32 device) {
    LockGuard lock(entries);
    const auto fd = table.available();
    if (fd < 0)
        return std::unexpected(Status::limit);
    if (!table.put(fd, nullptr, flags & O_CLOEXEC))
        return std::unexpected(Status::no_memory);
    ScopeExit cancel{[&] { table.erase(fd); }};
    UniqueResource<void *, free_bytes> storage{
        allocate_bytes(sizeof(Description), alignof(Description))};
    if (!storage)
        return std::unexpected(Status::no_memory);
    auto slot = take_cursor();
    if (!slot)
        return std::unexpected(slot.error());
    auto &cursor = slot->get();
    cursor.set(0, flags & O_APPEND);
    auto *file =
        ::new (storage.release()) Description{flags & O_ACCMODE, device, &cursor, port, *slot};
    ++pending;
    cancel.release();
    return Reservation{{fd, file}};
}

int publish(Reservation reservation) {
    const auto [fd, file] = reservation.release();
    LockGuard lock(entries);
    --pending;
    table.publish(fd, file);
    return fd;
}

extern "C" {
int close(int fd) {
    LockGuard lock(entries);
    auto *file = table.get(fd);
    if (!file)
        return fail(EBADF);
    table.erase(fd);
    drop(file);
    return 0;
}

int dup(int fd) {
    return duplicate(fd, -1);
}

int dup2(int source, int target) {
    return target < 0 ? fail(EBADF) : duplicate(source, target);
}

int fcntl(int fd, int op, ...) {
    int flags = 0;
    if (op == F_SETFL || op == F_SETFD) {
        va_list args;
        va_start(args, op);
        flags = va_arg(args, int);
        va_end(args);
    }
    if (op == F_GETFD || op == F_SETFD)
        return descriptor_flags(fd, op, flags);
    auto file = acquire(fd);
    if (!file)
        return fail(EBADF);
    auto &cursor = *file->cursor;
    auto guard = cursor.mutex.lock();
    if (!guard)
        return fail(guard.error());
    if (op == F_GETFL)
        return file->access | (cursor.append() ? O_APPEND : 0);
    if (op != F_SETFL || (flags & ~(O_ACCMODE | O_APPEND)))
        return fail(EINVAL);
    cursor.set(cursor.position(), flags & O_APPEND);
    return 0;
}

int isatty(int fd) {
    const auto file = acquire(fd);
    if (file && file->terminal())
        return 1;
    errno = file ? ENOTTY : EBADF;
    return 0;
}
}
} // namespace xc::libc::io

xc::Result<xc::u64> xc::crt::fork_resources() {
    using namespace libc::io;
    LockGuard lock(entries);
    if (pending)
        return std::unexpected(Status::busy);
    Mapping prepared;
    if (terminals && !shared_console) {
        auto memory = shared_page();
        if (!memory)
            return std::unexpected(memory.error());
        prepared = std::move(*memory);
        auto &copy = *::new (prepared.data()) Console{};
        for (unsigned i = 0; i < 3; ++i)
            copy.streams[i].state = initial.streams[i].state;
        copy.input = initial.input;
    }
    auto result = snapshot_process();
    if (!result)
        return result;
    cursors.inherited();
    if (prepared) {
        shared_console = std::move(prepared);
        console = shared_console.data<Console>();
        input.cursor = &console->streams[0];
        output.cursor = &console->streams[1];
        diagnostic.cursor = &console->streams[2];
    }
    return result;
}
