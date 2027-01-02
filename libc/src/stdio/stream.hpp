#pragma once
#include <stdio.h>
#include <xc/thread.hpp>

// Every public operation holds this stream's lock for the entire call.
// Read-ahead belongs to this stream. Writes reach the descriptor before return.
struct XcFile {
    xc::Mutex lock;
    int fd, access;
    bool eof{}, error{};
    int pushed{EOF};
    unsigned char input[BUFSIZ]{};
    size_t first{}, end{};

    constexpr XcFile(int descriptor, int mode) : fd(descriptor), access(mode) {}

    size_t pending() const { return end - first + (pushed != EOF); }

    int seek(off_t offset, int whence);
    size_t receive(void *buffer, size_t n);
    size_t send(const void *buffer, size_t n);
    int next();
};
