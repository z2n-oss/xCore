#pragma once
#include "client/command_line.hpp"
#include "client/console.hpp"
#include "client/files.hpp"
#include <xc/program.hpp>

namespace cli {
using namespace services;

inline bool has_arguments(const abi::Startup &program) {
    auto *p = program.arguments();
    while (space(*p))
        ++p;
    return *p != 0;
}

class Arguments {
    char input_[abi::max_args];
    char *cursor_;

  public:
    explicit Arguments(const abi::Startup &program) {
        copy_string(input_, sizeof(input_), program.arguments());
        cursor_ = skip_spaces(input_);
    }

    Arguments(const Arguments &) = delete;
    Arguments &operator=(const Arguments &) = delete;

    bool empty() const { return !*cursor_; }

    const char *rest() const { return cursor_; }

    bool take(const char *flag) {
        auto *end = cursor_;
        while (*flag)
            if (*end++ != *flag++)
                return false;
        if (*end && !space(*end))
            return false;
        cursor_ = skip_spaces(end);
        return true;
    }

    Result<const char *> word() { return next_word(cursor_); }

    Result<fs::Target> target() { return word().and_then(fs::resolve); }
};

inline int finish(Status rc) {
    report(rc);
    return rc == Status::ok ? 0 : 1;
}

inline int usage(const char *syntax) {
    println("usage: {}", syntax);
    return 2;
}
} // namespace cli
