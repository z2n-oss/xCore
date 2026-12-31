#include "../kernel/diag/trace.hpp"
#include "../tests/qemu/guest.hpp"
#include <cstring>

int main(int argc, char **argv) try {
    using namespace checks;
    using namespace kernel::trace;
    require(argc > 5, "use xmake run profile");
    std::signal(SIGPIPE, SIG_IGN);
    alarm(120);
    Config config{argv[1], argv[2], argv[3], argv[4], {}, {"qemu-system-x86_64"}};
    auto machine = reserve_machine(config);
    config.qemu.insert(config.qemu.end(), argv + 5, argv + argc);
    std::cout << "Profiling " << config.accelerator << " on " << config.cpus << " CPUs\n";
    Guest guest(config);
    guest.boot(config.cpus);
    guest.expect("dynamic", "DYNAMIC FINI PASS");
    guest.expect("hello trace", "Hello, trace!");
    guest.expect("vmtest", "VM PASS");
    guest.expect("forktest", "FORK PASS");
    guest.expect("selftest", "SELFTEST PASS");
    guest.expect("svc restart tmpfs", "last=stopped");
    guest.expect("smp", "SMP PASS");
    guest.shutdown();
    std::ifstream source(config.path(".log"), std::ios::binary);
    std::string bytes(std::istreambuf_iterator<char>{source}, {});
    auto pos = bytes.find("XCTRACE");
    require(pos != bytes.npos && bytes.size() - pos >= sizeof(Header), "missing trace");
    Header header;
    std::memcpy(&header, bytes.data() + pos, sizeof(header));
    require(header.size == sizeof(Record) && header.count &&
                bytes.size() - pos == sizeof(Header) + sizeof(Record) * header.count,
            "partial trace");
    const auto output = config.dir / ("index-" + config.cpus + ".trace");
    std::ofstream file(output, std::ios::binary);
    file.write(bytes.data() + pos, bytes.size() - pos);
    file.close();
    require(bool(file), "cannot save trace");
    std::cout << header.count << " records in " << output << '\n';
    return 0;
} catch (const std::exception &error) {
    std::cerr << "profile failed: " << error.what() << '\n';
    return 1;
}
