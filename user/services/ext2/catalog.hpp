#pragma once
#include "directory.hpp"
#include "services/files/backing.hpp"
#include "services/files/leases.hpp"
#include "services/files/order.hpp"

namespace services::ext2 {
// A single listener owns the sparse catalog. A key names one grant,
// while the inode generation groups all independent opens of the file.
class Catalog {
    struct Header;
    struct Page;
    struct Grant;

  public:
    Catalog(Disk &disk, fs::Backing memory, fs::Leases leases = {})
        : disk_(disk), memory_(memory), leases_(leases) {}

    Catalog(const Catalog &) = delete;
    Catalog &operator=(const Catalog &) = delete;

    class [[nodiscard]] Pending {
        friend class Catalog;
        Catalog *owner_;
        Grant *row_;
        u64 key_;

        Pending(Catalog &owner, Grant &row, u64 key) : owner_(&owner), row_(&row), key_(key) {}

      public:
        Pending(const Pending &) = delete;
        Pending &operator=(const Pending &) = delete;
        Pending(Pending &&other) noexcept;
        ~Pending();

        // All failure-prone work precedes publication. The caller has
        // checked this inode and its requested rights before binding.
        void publish(const Inode &node) noexcept;
    };

    Status attach();
    Status collect();
    Result<Pending> bind(abi::ReplyToken token, Handle lease, u64 rights);
    Result<Inode> access(u64 key, u64 rights = 0);
    bool opened(const Inode &node);
    u16 visible_links(const Inode &node);

    u32 private_inode() const { return orphanage_.number; }

    // Before removing a last visible name, add a physical link for any
    // open descriptions. The namespace owner still subtracts one link.
    Status preserve(Inode &node);
    Status undo(Inode &node);

  private:
    Disk &disk_;
    fs::Backing memory_;
    fs::Leases leases_;
    Inode orphanage_;
    u64 resident_{}, partial_{}, keys_{}, files_{};

    bool ready_{};

    Header &header() const;
    Grant &grant(u64 at) const;
    u64 offset(const void *item) const;
    auto pages();
    auto partial();
    auto keys();
    auto files();
    Status restore();
    Status recover(Page &page);
    bool index(Grant &row);
    Result<Grant *> reserve();
    void discard(Grant &row);
    Status close(Grant &row);
    Status scan_orphans(bool reclaim);
    Status reclaim(Inode &node, u64 cursor = 0);
};
} // namespace services::ext2
