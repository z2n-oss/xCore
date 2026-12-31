#pragma once
#include "guest.hpp"
#include "../../tools/manifest.hpp"
#include <xc/boot/archive.hpp>
#include <xc/elf/dynamic.hpp>
#include <cstring>

namespace checks {
class Fixtures {
    using Buffer = std::vector<xc::u8>;
    Buffer bytes_;
    xc::boot::Archive index_{};

    template <class F> void add(std::string_view name, F change) {
        const auto source = index_.find("dynamic");
        require(source >= 0 && index_.count < index_.capacity,
                "missing fixture program or capacity");
        const auto file = index_.entries[source];
        Buffer copy(bytes_.begin() + file.offset, bytes_.begin() + file.offset + file.size);
        xc::elf::Image image;
        xc::elf::Dynamic dynamic;
        require(image.parse_user({copy.data(), copy.size()}) && dynamic.parse(image),
                "cannot inspect test program");
        change(copy, image, dynamic);
        auto &record = index_.entries[index_.count++];
        require(name.size() < sizeof(record.name), "fixture name too long");
        record = {};
        std::memcpy(record.name, name.data(), name.size());
        record.offset = bytes_.size();
        record.size = copy.size();
        bytes_.insert(bytes_.end(), copy.begin(), copy.end());
        bytes_.resize(xc::align_up(bytes_.size()));
    }

    static void replace(Buffer &copy, const xc::u8 *at, const char *replacement) {
        auto offset = size_t(at - copy.data());
        const auto n = std::strlen(replacement);
        require(offset < copy.size() && n < copy.size() - offset && !copy[offset + n],
                "unexpected string size");
        std::memcpy(copy.data() + offset, replacement, n);
    }

    void service_workloads() {
        using namespace xc::units;
        const auto slot = index_.find(filename);
        require(slot >= 0, "missing service manifest");
        const auto &old = index_.entries[slot];
        Manifest manifest;
        require(manifest.decode({bytes_.data() + old.offset, old.size}), "bad manifest");
        units_compiler::Source source;
        source.max_applications = manifest.header.max_applications;
        for (xc::u32 i = 0; i < manifest.header.count; ++i) {
            auto &record = source.records.emplace_back();
            record.unit = manifest.units[i];
            for (const auto prior : manifest.after(i))
                record.after.append(manifest.units[prior].name).append(" ");
        }
        // Force the real probe to fail once on a cold boot. The operator
        // must be able to bring up both services from the same shell.
        for (const auto *name : {"tmpfs", "echo"}) {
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
        const auto bytes = units_compiler::compile(source);
        require(manifest.decode({bytes.data(), bytes.size()}) && !check_policy(manifest, index_),
                "invalid test services");
        // Repack in directory order. Each entry starts on its own page.
        Buffer next(xc::page_size);
        for (xc::u32 i = 0; i < index_.count; ++i) {
            auto &record = index_.entries[i];
            const auto *data = bytes_.data() + record.offset;
            if (i == xc::u32(slot)) {
                data = bytes.data();
                record.size = bytes.size();
            }
            record.offset = next.size();
            next.insert(next.end(), data, data + record.size);
            next.resize(xc::align_up(next.size()));
        }
        bytes_.swap(next);
    }

    void loader_workloads() {
        using xc::elf::Tag;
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
        require(input && input.tellg() >= std::streamoff(sizeof(index_)),
                "cannot read boot archive");
        bytes_.resize(size_t(input.tellg()));
        input.seekg(0);
        input.read(reinterpret_cast<char *>(bytes_.data()), bytes_.size());
        std::memcpy(&index_, bytes_.data(), sizeof(index_));
        require(input && index_.valid(bytes_.size()), "invalid boot archive");
    }

  public:
    std::string text(const Config &config, const char *name) {
        read_archive(config);
        const auto i = index_.find(name);
        require(i >= 0, "missing reference file");
        const auto &file = index_.entries[i];
        return {reinterpret_cast<const char *>(bytes_.data() + file.offset), size_t(file.size)};
    }

    void build(const Config &config) {
        read_archive(config);
        // Only the test volume receives these variants. Production boot
        // artifacts and all original files remain unchanged.
        if (config.mode == "services")
            service_workloads();
        else
            loader_workloads();

        require(index_.valid(bytes_.size()), "invalid test fixture archive");
        std::memcpy(bytes_.data(), &index_, sizeof(index_));
        std::ofstream file(config.path(".xar"), std::ios::binary);
        file.write(reinterpret_cast<const char *>(bytes_.data()), bytes_.size());
        file.close();
        require(bool(file), "cannot write test fixture archive");
        Child tool;
        tool.start({config.dir / "mkimage", "volume", config.path(".img"),
                    config.dir / "BOOTX64.EFI", config.dir / "kernel.elf", config.path(".xar"),
                    config.firmware_config});
        require(tool.exited(15s), "test fixture packaging failed");
    }
};
} // namespace checks
