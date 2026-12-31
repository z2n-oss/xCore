#pragma once
#include "handles.hpp"

namespace kernel {
// Hold the destination banks through CQ or mailbox publication. The
// preflight has no side effects on error. On success each populated
// position owns one distinct handle, even for repeated source objects.
class [[nodiscard]] GrantBatch {
    Guard destination_[HandleTable::count];
    Handle grants_[abi::depth]{};

  public:
    [[nodiscard]] Result<u32> transfer(Process &sender, Process &server,
                                       const abi::Submission *items, u32 count);

    Handle operator[](unsigned i) const { return grants_[i]; }
};
} // namespace kernel
