#pragma once
#include "discovery.hpp"
#include "protocol/sessions.hpp"
#include <xc/objects.hpp>

namespace services::identity {
// Keep the mapping alive across every borrowed Credentials view.
class Sessions {
    Mapping memory_;

    Result<Credentials> read(const Result<Subject> &subject) const {
        if (!subject)
            return std::unexpected(subject.error());
        return Projection{memory_.data(), memory_.size()}.lookup(*subject);
    }

  public:
    Status open() {
        const auto handle = service(Slot::sessions);
        if (!handle)
            return Status::ok;
        auto view = Mapping::map(handle);
        if (!view)
            return view.error();
        if (!Projection{view->data(), view->size()})
            return Status::bad_image;
        memory_ = std::move(*view);
        return Status::ok;
    }

    bool enabled() const { return bool(memory_); }

    Result<Credentials> resolve(abi::ReplyToken token) const {
        if (!memory_)
            return Credentials{};
        return read(request_subject(token));
    }

    Result<Credentials> current() const {
        if (!memory_)
            return std::unexpected(Status::unavailable);
        return read(current_subject());
    }
};
} // namespace services::identity
