#pragma once
#include <xc/result.hpp>
#include <xc/units.hpp>

namespace supervision {
using namespace xc;
using namespace xc::units;

// A validated boot graph is immutable for the lifetime of the supervisor.
class Catalog {
    Manifest manifest_{};
    u32 order_[capacity]{}, images_[capacity]{}, shell_{};

    Catalog() = default;

  public:
    [[nodiscard]] static Result<Catalog> decode(Bytes bytes, const boot::Archive &archive) {
        Catalog catalog;
        auto &manifest = catalog.manifest_;
        if (!manifest.decode(bytes, catalog.order_) || check_policy(manifest, archive))
            return std::unexpected(Status::bad_image);
        catalog.shell_ = manifest.find("shell");
        for (u32 i = 0; i < catalog.count(); ++i)
            catalog.images_[i] = archive.find(catalog.unit(i).image);
        return catalog;
    }

    u32 count() const { return manifest_.header.count; }

    u32 shell() const { return shell_; }

    u32 image(u32 i) const { return images_[i]; }

    const Unit &unit(u32 i) const { return manifest_.units[i]; }

    u32 ordered(u32 slot, bool reverse) const {
        return order_[reverse ? count() - 1 - slot : slot];
    }

    [[nodiscard]] Result<u32> find(const char *name) const {
        const auto index = manifest_.find(name);
        if (index < 0)
            return std::unexpected(Status::missing);
        return u32(index);
    }
};
} // namespace supervision
