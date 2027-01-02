#pragma once
#include "storage.hpp"
#include <xc/result.hpp>
#include <xc/units.hpp>

namespace supervision {
using namespace xc;
using namespace xc::units;

// The manager keeps the validated manifest in its read-only archive.
// Only the image resolutions and the reverse dependency index need storage.
class Catalog {
    struct Binding {
        u32 image{}, first{};
    };

    Manifest manifest_;
    Storage<Binding> bindings_;
    Storage<u32> followers_;
    u32 shell_{};
    bool accounts_{};

    Catalog() = default;

  public:
    [[nodiscard]] static Result<Catalog> decode(Bytes bytes, const boot::Archive &archive) {
        Catalog catalog;
        auto &manifest = catalog.manifest_;
        if (!manifest.decode(bytes))
            return std::unexpected(Status::bad_image);
        const auto n = manifest.header.count;
        const auto edges = manifest.header.edges;
        catalog.bindings_ = records<Binding>(n);
        catalog.followers_ = records<u32>(edges);
        auto *bindings = catalog.bindings_.get();
        if (!bindings || (edges && !catalog.followers_))
            return std::unexpected(Status::no_memory);
        auto bind = [&](u32 i, u32 image) { bindings[i].image = image; };
        if (check_policy(manifest, archive, bind))
            return std::unexpected(Status::bad_image);
        catalog.shell_ = manifest.find("shell");
        catalog.accounts_ = manifest.find("identity") < n;

        // Prefix sums give the end of each range. Fill backwards to
        // preserve declaration order and leave only the starting offsets.
        for (u32 i = 0; i < n; ++i)
            for (auto before : manifest.after(i))
                ++bindings[before].first;
        for (u32 i = 1; i < n; ++i)
            bindings[i].first += bindings[i - 1].first;
        for (u32 i = n; i-- > 0;)
            for (auto before : manifest.after(i))
                catalog.followers_.get()[--bindings[before].first] = i;
        return catalog;
    }

    u32 count() const { return manifest_.header.count; }

    u32 application_limit() const { return manifest_.header.max_applications; }

    u32 shell() const { return shell_; }

    bool accounts() const { return accounts_; }

    u32 image(u32 i) const { return bindings_.get()[i].image; }

    const Unit &unit(u32 i) const { return manifest_.units[i]; }

    u32 ordered(u32 slot) const { return manifest_.ordered(slot); }

    std::span<const u32> after(u32 i) const { return manifest_.after(i); }

    std::span<const u32> followers(u32 i) const {
        const auto *bindings = bindings_.get();
        const auto start = bindings[i].first;
        const auto end = i + 1 < count() ? bindings[i + 1].first : manifest_.header.edges;
        if (start == end)
            return {};
        return {followers_.get() + start, end - start};
    }

    [[nodiscard]] Result<u32> find(const char *name) const {
        const auto id = manifest_.find(name);
        if (id == count())
            return std::unexpected(Status::missing);
        return id;
    }
};
} // namespace supervision
