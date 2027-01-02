#pragma once
#include "guest.hpp"
#include "../../tools/manifest.hpp"
#include "../../tools/archive.hpp"
#include <xc/elf/dynamic.hpp>
#include <cstring>

namespace checks {
class Fixtures {
    using Buffer = std::vector<xc::u8>;
    Buffer bytes_;
    xc::boot::Archive index_{};
    packing::Files files_;

    template <class F> void add(std::string_view name, F change) {
        auto copy = files_.at("dynamic");
        xc::elf::Image image;
        xc::elf::Dynamic dynamic;
        require(image.parse_user({copy.data(), copy.size()}) && dynamic.parse(image),
                "cannot inspect test program");
        change(copy, image, dynamic);
        require(files_.try_emplace(std::string(name), std::move(copy)).second,
                "duplicate fixture image");
    }

    static void replace(Buffer &copy, const xc::u8 *at, const char *replacement) {
        auto offset = size_t(at - copy.data());
        const auto n = std::strlen(replacement);
        require(offset < copy.size() && n < copy.size() - offset && !copy[offset + n],
                "unexpected string size");
        std::memcpy(copy.data() + offset, replacement, n);
    }

    void decode_services(xc::units::Manifest &manifest) const {
        const auto slot = index_.find(xc::units::filename);
        require(slot >= 0 && manifest.decode(index_.file(slot)), "bad service manifest");
    }

    units_compiler::Source service_source(xc::units::Manifest &manifest) const {
        decode_services(manifest);
        units_compiler::Source source;
        source.max_applications = manifest.header.max_applications;
        for (xc::u32 i = 0; i < manifest.header.count; ++i) {
            auto &record = source.records.emplace_back();
            record.unit = manifest.units[i];
            for (const auto prior : manifest.after(i))
                record.after.append(manifest.units[prior].name).append(" ");
        }
        return source;
    }

    void raw_volume(Buffer owner) {
        using namespace xc::units;
        Manifest manifest;
        auto source = service_source(manifest);
        // The raw driver and FAT owner exist only in this private test
        // archive. Keep the normal driver deadlines and dependency order.
        auto &block = source.records.at(manifest.find("block")).unit;
        auto &volume = source.records.at(manifest.find("ext2")).unit;
        const auto login = manifest.find("identity");
        require(login < source.records.size() &&
                    xc::copy_string(block.args, sizeof(block.args), "raw") &&
                    xc::copy_string(volume.name, sizeof(volume.name), "fat32") &&
                    xc::copy_string(volume.image, sizeof(volume.image), "fat32"),
                "cannot configure raw test volume");
        source.records.erase(source.records.begin() + login);
        files_.erase("ext2");
        files_.erase("identity");
        files_.emplace("fat32", std::move(owner));
        files_.at(filename) = units_compiler::compile(source);
    }

    void service_workloads() {
        using namespace xc::units;
        Manifest manifest;
        auto source = service_source(manifest);
        // Force the real probe to fail once on a cold boot. The operator
        // must be able to bring up both services from the same shell.
        for (const auto *name : {"tmpfs", "echo", "rtc"}) {
            const auto i = manifest.find(name);
            require(i < manifest.header.count, "missing optional test service");
            source.records[i].unit.autostart = 0;
        }
        const auto probe = manifest.find("boot-check");
        require(probe < manifest.header.count, "missing boot probe");
        source.records[probe].after.clear();
        source.records[probe].unit.restart = Restart::never;

        // Place the fault and dependency probes beyond the old unit
        // and bitmap boundaries. Only the services test archive grows.
        std::string jobs;
        for (unsigned i = 0; i < 97; ++i)
            jobs += "[manual" + std::to_string(i) + "]\nimage=probe\ntype=oneshot\nautostart=no\n";
        auto extra = units_compiler::parse(jobs + R"(
[not-ready]
image=spin
autostart=no
timeout_ms=50
stop_ms=30

[storm]
image=fault
args=invalid
type=oneshot
autostart=no
restart=on-failure
burst=2
backoff_ms=15

[dependent]
image=probe
type=oneshot
autostart=no
after=storm

[blocked-job]
image=spin
type=periodic
autostart=no
period_ms=50
timeout_ms=50
stop_ms=30
)");
        for (auto &item : extra.records)
            source.records.push_back(std::move(item));
        files_.at(filename) = units_compiler::compile(source);
    }

    void loader_workloads() {
        using xc::elf::Tag;
        // Place every production image beyond byte-sized IDs. Empty
        // entries grow the directory without inflating payload storage.
        for (unsigned i = 0; i < 257; ++i)
            require(files_.try_emplace("0-boundary-" + std::to_string(i)).second,
                    "duplicate boundary fixture");
        add("short-elf", [](Buffer &copy, const auto &, const auto &) {
            copy.resize(sizeof(xc::elf::Header) - 1);
        });
        add("wrong-machine", [](Buffer &copy, const auto &, const auto &) {
            reinterpret_cast<xc::elf::Header *>(copy.data())->machine = 183;
        });
        add("missing-interp", [](Buffer &copy, const auto &image, const auto &) {
            require(image.interpreter(), "missing interpreter");
            replace(copy, reinterpret_cast<const xc::u8 *>(image.interpreter()), "/boot/ld-ghost");
        });
        add("missing-lib", [](Buffer &copy, const auto &image, const auto &dynamic) {
            const auto table = image.bytes_at(dynamic.value(Tag::strings));
            const auto name = dynamic.value(Tag::needed);
            require(table.contains(name, 12) &&
                        std::memcmp(table.data + name, "libchain.so", 12) == 0,
                    "unexpected dependency");
            replace(copy, table.data + name, "libghost.so");
        });
        add("missing-symbol", [](Buffer &copy, const auto &image, const auto &dynamic) {
            const auto table = image.bytes_at(dynamic.value(Tag::strings));
            const auto size = dynamic.value(Tag::strings_size);
            require(size <= table.size, "bad strings");
            for (size_t i = 0; i + 8 <= size; ++i) {
                if (std::memcmp(table.data + i, "combine", 8) == 0) {
                    replace(copy, table.data + i, "no_func");
                    return;
                }
            }
            throw std::runtime_error("expected imported function");
        });
        add("bad-relocation", [](Buffer &copy, const auto &image, const auto &dynamic) {
            const auto table = image.bytes_at(dynamic.value(Tag::rela));
            require(table.size >= sizeof(xc::elf::Rela), "missing relocation");
            const auto offset = table.data - copy.data();
            reinterpret_cast<xc::elf::Rela *>(copy.data() + offset)->offset = ~xc::u64{};
        });
    }

    void read_archive(const Config &config) {
        std::ifstream input(config.dir / "boot.xar", std::ios::binary | std::ios::ate);
        require(input && input.tellg() >= std::streamoff(sizeof(xc::boot::Archive::Header)),
                "cannot read boot archive");
        bytes_.resize(size_t(input.tellg()));
        input.seekg(0);
        input.read(reinterpret_cast<char *>(bytes_.data()), bytes_.size());
        index_ = xc::boot::Archive::view({bytes_.data(), bytes_.size()});
        require(input && index_.valid(), "invalid boot archive");
    }

  public:
    std::string text(const Config &config, const char *name) {
        read_archive(config);
        const auto i = index_.find(name);
        require(i >= 0, "missing reference file");
        const auto file = index_.file(i);
        return {reinterpret_cast<const char *>(file.data), file.size};
    }

    void build(const Config &config) {
        read_archive(config);
        // Only the test volume receives these variants. Production boot
        // artifacts and all original files remain unchanged.
        files_.clear();
        for (xc::u32 i = 0; i < index_.count(); ++i) {
            const auto item = index_.entry(i);
            files_.try_emplace(item.name, item.bytes.data, item.bytes.data + item.bytes.size);
        }
        auto firmware = config.firmware_config;
        auto alternate = [&](const std::string &name, const char *suffix = ".elf") {
            std::ifstream program(config.dir / (name + suffix), std::ios::binary);
            Buffer bytes(std::istreambuf_iterator<char>(program), {});
            require(!bytes.empty(), "missing alternate program");
            return bytes;
        };
        if (config.mode == "adoption")
            files_.at("shell") = alternate(config.mode);
        else if (config.mode == "mixed") {
            for (const auto *name : {"mixed", "tmpcheck"})
                files_.emplace(name, alternate(name));
        } else if (config.mode == "block") {
            raw_volume(alternate("blocktest"));
        } else if (config.mode == "storage") {
            raw_volume(alternate("fat32"));
            files_.emplace("storage", alternate("storage"));
            files_.emplace("fdtest", alternate("fdtest"));
        } else if (config.mode == "rootio") {
            files_.emplace("rootio", alternate("rootio"));
        } else if (config.mode == "identity") {
            files_.at("identity") = alternate("commitcheck");
        } else if (config.mode == "root") {
            for (const auto *name : {"accesscheck", "idtest", "symlinks", "fdtest"})
                files_.emplace(name, alternate(name));
        } else if (config.mode == "libc") {
            for (const auto *name :
                 {"cmain", "cppmain", "ownercheck", "fdtest", "idtest", "calendar", "convert",
                  "environment", "locale", "jump", "stdio", "threads"})
                files_.emplace(name, alternate(name));
#ifdef XCORE_LLVM_RUNTIMES
            files_.emplace("libthrower.so", alternate("libthrower", ".so"));
            for (const auto *name : {"floats", "exceptions", "cross", "threaded", "hosted"})
                files_.emplace(name, alternate(name));
#endif
        } else if (config.mode == "construction") {
            files_.emplace("construction", alternate(config.mode));
            firmware = config.path(".cfg");
            std::ofstream output(firmware);
            output << "kernel=\\KERNEL.ELF\narchive=\\BOOT.XAR\ninit=construction\n";
            output.close();
            require(bool(output), "cannot select alternate root");
        } else if (config.mode == "services")
            service_workloads();
        else
            loader_workloads();

        bytes_ = packing::encode(files_);
        files_.clear();
        index_ = xc::boot::Archive::view({bytes_.data(), bytes_.size()});
        xc::units::Manifest manifest;
        decode_services(manifest);
        require(!check_policy(manifest, index_), "invalid test services");
        std::ofstream file(config.path(".xar"), std::ios::binary);
        file.write(reinterpret_cast<const char *>(bytes_.data()), bytes_.size());
        file.close();
        require(bool(file), "cannot write test fixture archive");
        Child tool;
        tool.start({config.dir / "mkimage", "volume", config.path(".img"),
                    config.dir / "BOOTX64.EFI", config.dir / "kernel.elf", config.path(".xar"),
                    firmware});
        require(tool.exited(15s), "test fixture packaging failed");
    }
};
} // namespace checks
