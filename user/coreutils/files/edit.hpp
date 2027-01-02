#pragma once
#include "coreutils/command.hpp"

namespace cli {
// A named edit is one operation at the owner. Never retry a mutation
// after a lost reply or separate a creation check from its mode.
inline int edit(const abi::Startup &startup, FileOp op) {
    Arguments args(startup);
    if (args.empty()) {
        line("error: path required");
        return 1;
    }
    const auto target = args.target();
    if (!target)
        return finish(target.error());

    const bool text = op == FileOp::write || op == FileOp::append;
    if (text && args.empty())
        return usage(op == FileOp::write ? "write FILE TEXT" : "append FILE TEXT");
    if (!text && !args.empty())
        return finish(Status::invalid);
    u64 options{};
    if (text || op == FileOp::create || op == FileOp::mkdir) {
        const auto permissions = op == FileOp::mkdir ? 0777 : 0666;
        options = fs::with_mode(0, permissions & ~file_creation_mask());
    }
    const auto result = fs::query(op, *target, options, args.rest());
    return finish(result ? Status::ok : result.error());
}

using PairOperation = Status(const fs::Target &, const fs::Target &);

// Each utility has one operation. Local linkage keeps the call direct.
static inline int pair(Arguments &args, PairOperation &operation, const char *syntax) {
    if (args.empty())
        return usage(syntax);
    const auto from = args.target();
    if (!from)
        return finish(from.error());
    if (args.empty())
        return usage(syntax);
    const auto to = args.target();
    if (!to)
        return finish(to.error());
    if (!args.empty())
        return usage(syntax);
    return finish(operation(*from, *to));
}
} // namespace cli
