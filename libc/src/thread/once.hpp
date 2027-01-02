#pragma once

namespace xc::libc {
// Only an active initializer links into the local thread's rollback chain.
// C++ exceptions and pthread_exit must both release a failed attempt.
class Once {
    volatile unsigned long *flag_{};
    Once *outer_{};

    void finish(unsigned long state);
    friend void abandon_once();

  public:
    explicit Once(volatile unsigned long &flag);
    Once(const Once &) = delete;
    Once &operator=(const Once &) = delete;

    ~Once() {
        if (flag_)
            finish(0);
    }

    explicit operator bool() const { return flag_; }

    void commit() { finish(~0ul); }
};

void abandon_once();
} // namespace xc::libc
