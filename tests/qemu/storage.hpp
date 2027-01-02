#pragma once
#include "guest.hpp"
#include <array>

namespace checks {
inline void relative_metadata(Guest &guest) {
    guest.quiet("cd /tmp");
    // Exercise a split context and the directory pointer in a fork.
    guest.expect("fdtest metadata " + std::string(4000, 'y'), "exit=48");
    guest.quiet("cd /");
}

namespace storage_test {
inline fs::path directory(const Config &config) {
    auto name = config.path("-disk-XXXXXX").string();
    if (!mkdtemp(name.data()))
        system_error("create private storage test directory");
    return name;
}

// Inspect the two shutdown flags independently of the guest implementation.
inline void checkpoint(const fs::path &volume, bool clean) {
    std::ifstream file(volume, std::ios::binary);
    std::array<unsigned char, 512> boot{};
    file.read(reinterpret_cast<char *>(boot.data()), boot.size());
    require(file && boot[11] == 0 && boot[12] == 2 && boot[16] == 2, "bad FAT test image");
    const auto reserved = boot[14] + 256u * boot[15];
    uint32_t sectors{};
    for (unsigned i = 0; i < 4; ++i)
        sectors |= uint32_t(boot[36 + i]) << (i * 8);
    for (unsigned i = 0; i < 2; ++i) {
        // The clean flag is bit 27 of the second FAT entry.
        file.seekg((reserved + uint64_t(i) * sectors) * 512 + 7);
        const auto flags = file.get();
        require(file && bool(flags & 8) == clean, "unexpected FAT shutdown flag");
    }
}

inline uint64_t running(Guest &guest, const std::string &name) {
    const auto until = Clock::now() + 10s;
    for (;;) {
        const auto status = guest.command("svc status " + name);
        if (status.contains("service  running"))
            return field(status, "pid=");
        require(Clock::now() < until, "storage service did not start\n" + status);
        poll(nullptr, 0, 10);
    }
}

inline void storage_stage(Guest &guest, std::string_view stage) {
    const auto until = Clock::now() + 10s;
    for (;;) {
        const auto report = guest.command("cat /tmp/storage-stage");
        if (report == stage)
            return;
        require(report != "failed\n" && Clock::now() < until, "storage client stalled\n" + report);
        poll(nullptr, 0, 10);
    }
}

inline void takeover(Guest &guest, const fs::path &volume) {
    guest.quiet("write /tmp/storage-stage waiting");
    const auto client = field(guest.command("bg storage hold"), "started pid=");
    storage_stage(guest, "held\n");
    guest.expect("cat /data/open", "error: not found");
    guest.quiet("write /data/open replacement");
    guest.quiet("sync");
    checkpoint(volume, true);

    // The shell asks the manager to retire the block owner. Applications
    // retain only the filesystem port throughout the replacement.
    for (const std::string name : {"fat32", "block"}) {
        const auto before = running(guest, name);
        guest.expect("crash " + name, "replacement ready");
        require(running(guest, name) != before, "storage service generation did not change");
        if (name == "block")
            running(guest, "fat32");
        guest.expect("cat /data/open", "replacement");
        guest.expect("ps", std::to_string(client) + "  storage  app");
        guest.expect("hello progress", "Hello, progress!");
    }
    guest.quiet("write /tmp/storage-stage resume");
    storage_stage(guest, "done\n");
    guest.quiet("rm /data/open");
    guest.quiet("sync");
}
} // namespace storage_test

// The disk outlives individual guests. Refresh and check only after the
// previous QEMU has stopped. Preserve the disk with its logs on failure.
class RootDisk {
    fs::path tool_, image_;

  public:
    explicit RootDisk(const Config &config, const fs::path &esp = {})
        : tool_(config.firmware_config.parent_path().parent_path() / "scripts/system_disk.py"),
          image_(storage_test::directory(config) / "system.img") {
        std::cout << "private root test disk " << image_ << '\n';
        refresh(esp.empty() ? config.dir / "xcore.img" : esp);
    }

    RootDisk(const RootDisk &) = delete;
    RootDisk &operator=(const RootDisk &) = delete;

    const fs::path &path() const { return image_; }

    void refresh(const fs::path &esp) const {
        Child tool;
        tool.start({"python3", tool_, image_, "--esp", esp});
        require(tool.exited(30s), "prepare system test disk");
    }

    void check() const {
        Child tool;
        tool.start({"python3", tool_, image_, "--check"});
        require(tool.exited(30s), "ext2 filesystem check");
    }

    void finish() const {
        check();
        fs::remove(image_);
        fs::remove(image_.parent_path());
    }
};

inline void storage(const Config &config, const fs::path &formatter) {
    using namespace storage_test;
    const auto directory = storage_test::directory(config);
    const auto seed = directory / "seed.img";
    const auto volume = directory / "volume.img";
    std::cout << "private storage test disk " << volume << '\n';
    Child tool;
    Arguments format = {"python3", formatter, seed};
    if (config.mode == "block")
        format.emplace_back("--blocktest");
    tool.start(std::move(format));
    require(tool.exited(15s) && fs::copy_file(seed, volume), "create storage fixture");
    checkpoint(volume, true);
    if (config.mode == "block") {
        // The private client assumes the FAT role and becomes ready only
        // after verifying, writing, flushing and restoring the scratch tail.
        Guest guest(config, "", volume);
        guest.boot();
        running(guest, "fat32");
        guest.expect("svc restart fat32", "fat32  service  running");
        guest.shutdown();
        Child compare;
        compare.start({"cmp", seed, volume});
        require(compare.exited(10s), "block test left different bytes on disk");
    } else {
        Guest guest(config, "", volume);
        guest.boot();
        running(guest, "fat32");
        // /data is a regular test directory in the private FAT root.
        guest.quiet("mkdir /data");
        guest.expect("ls /", "data/");
        guest.quiet("mkdir /data/records");
        guest.expect("storage create", "STORAGE PASS");
        guest.expect("ls /data/records", ".bin  4609 bytes");
        guest.quiet("mkdir /data/sub");
        guest.quiet("write /data/sub/value durable");
        guest.quiet("append /data/sub/value -file");
        guest.quiet("mv /data/sub/value /data/renamed");
        guest.quiet("rmdir /data/sub");
        guest.expect("cp /data/renamed /data/RENAMED", "error: already exists or state changed");
        guest.expect("cat /data/renamed", "durable-file");
        guest.quiet("cp /data/renamed /tmp/saved");
        guest.quiet("write /data/renamed longer-than-the-source");
        guest.quiet("cp /tmp/saved /data/renamed");
        guest.quiet("rm /tmp/saved");
        guest.expect("fdtest data", "exit=47");
        takeover(guest, volume);
        guest.quiet("write /data/shutdown graceful");
        guest.shutdown();
    }
    checkpoint(volume, true);
    if (config.mode == "storage") {
        Guest fresh(config, "-fresh", volume);
        fresh.boot();
        running(fresh, "fat32");
        fresh.expect("storage verify", "STORAGE PASS");
        require(fresh.command("cat /data/renamed") == "durable-file\n", "stale destination tail");
        fresh.expect("cat /data/shutdown", "graceful");
        fresh.expect("ls /data/sub", "error: not found");
        fresh.expect("cat /data/open", "error: not found");
        fresh.quiet("write /data/pending uncommitted");
        // Child's destructor kills QEMU without delivering a guest shutdown.
    }
    if (config.mode == "storage") {
        checkpoint(volume, false);
        Guest dirty(config, "-dirty", volume);
        dirty.boot();
        running(dirty, "fat32");
        dirty.expect("cat /data/renamed", "durable-file");
        dirty.expect("write /data/denied bad", "error: read-only");
        dirty.expect("sync", "error: read-only");
        dirty.quiet("write /tmp/rescue available");
        dirty.expect("cat /tmp/rescue", "available");
        dirty.shutdown();
        checkpoint(volume, false);
    }
    // Retain both images and all transcripts on any failure.
    fs::remove(volume);
    fs::remove(seed);
    fs::remove(directory);
}
} // namespace checks
