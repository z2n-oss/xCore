#pragma once
#include "inode.hpp"
#include "services/files/disk.hpp"

namespace services::ext2 {
// One caller owns a mounted volume. There is no metadata writeback worker.
// Checkpoint only after the entire namespace edit has completed.
class Disk {
  public:
    explicit Disk(fs::SectorIO &io) : io_(io) {}

    Disk(const Disk &) = delete;
    Disk &operator=(const Disk &) = delete;

    Status mount();
    Status begin();
    Status sync();
    Status fail(Status reason = Status::bad_image);

    Status status() const { return error_; }

    bool read_only() const { return read_only_; }

    bool dirty() const { return dirty_; }

    u32 block_size() const { return bytes_; }

    u32 now() const { return now_; }

    void set_time(i64 seconds);

    u64 serial() const { return serial_; }

    u32 free_blocks() const { return free_blocks_; }

    u32 free_inodes() const { return free_inodes_; }

    bool valid_inode(u32 number) const {
        return number == root_inode || (number >= first_inode_ && number <= inodes_);
    }

    Result<Inode> inode(u32 number);
    Result<Inode> create(u16 mode, u32 uid, u32 gid, u32 parent = root_inode);
    Status save(const Inode &node);
    Status release(Inode &node);
    Status truncate(Inode &node, u64 size);
    Result<usize> read(const Inode &node, u64 offset, void *out, usize count);
    Result<usize> write(Inode &node, u64 offset, Bytes data);

  private:
    enum class Map { blocks, inodes };

    struct Group {
        u32 index, start, count, reserved, bitmap, imap, table;
        u16 blocks, inodes, directories;
    };

    struct Slot {
        Group group;
        u32 bit, generation;
    };

    // One mount has exclusive access to the device window. Only metadata
    // uses single-sector reads. Keep one page of private, clean copies.
    static constexpr usize slots = page_size / fs::sector_size;
    u64 tags_[slots]{}; // LBA plus one. Zero is vacant.
    u8 sectors_[slots][fs::sector_size];
    usize victim_{};

    fs::SectorIO &io_;
    Status error_{Status::unavailable};
    bool dirty_{}, read_only_{true}, sparse_{};
    u32 bytes_{}, inode_bytes_{}, first_{}, blocks_{}, inodes_{}, groups_{};
    u32 per_group_{}, per_inode_group_{}, first_inode_{}, table_size_{}, descriptors_{};
    u32 free_blocks_{}, free_inodes_{}, now_{};
    u64 serial_{};

    Status fetch(u64 sector, void *out, usize count = 1);
    Status put(u64 sector, const void *data, usize count = 1);
    Status barrier();
    Status load(u32 block, void *out);
    Status store(u32 block, const void *data);
    Status verify();
    Result<Group> group(u32 index);
    bool metadata(const Group &g, u32 block) const;
    Status data_block(u32 block);
    Status change(Group &g, Map map, u32 bit, bool allocate, bool directory = false);
    Result<Slot> vacancy(Map map, u32 hint);
    Result<u32> allocate_block(u32 hint);
    Status free_block(u32 block);

    Result<u64> location(u32 number, bool allocated);
    Status encode(const Inode &node, bool fresh = false);
    Status live(const Inode &node);
    Status valid_size(const Inode &node, u64 size) const;

    struct Mapping {
        u32 block{}, missing{};
        bool fresh{};
    };

    Result<Mapping> lookup(const Inode &node, u64 index, bool initial = false,
                           Inode *grow = nullptr);
    Status clear_tail(const Inode &node, u64 end);
    Status trim(Inode &node, u64 size);
};
} // namespace services::ext2
