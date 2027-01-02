#pragma once
#include <xc/memory.hpp>
#include <xc/text.hpp>

namespace services::fs {
using namespace xc;

// Optional output of a checked directory walk. The path is assembled
// from resolved components, never from a lexical rewrite of the input.
// The caller owns the private scratch space, including the terminator.
class Canonical {
    char *path_;
    usize capacity_, size_{};

  public:
    Canonical(char *path, usize capacity) : path_(path), capacity_(capacity) { reset(); }

    void reset() {
        path_[0] = '/';
        path_[1] = 0;
        size_ = 1;
    }

    void up() {
        while (size_ > 1 && path_[size_ - 1] != '/')
            --size_;
        if (size_ > 1)
            --size_;
        path_[size_] = 0;
    }

    bool append(const char *part, usize count) {
        if (size_ + (size_ > 1) + count >= capacity_)
            return false;
        if (size_ > 1)
            path_[size_++] = '/';
        memcpy(path_ + size_, part, count);
        size_ += count;
        path_[size_] = 0;
        return true;
    }

    const char *path() const { return path_; }
};
} // namespace services::fs
