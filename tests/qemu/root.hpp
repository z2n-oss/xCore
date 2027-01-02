#pragma once
#include "storage.hpp"
#include <random>

namespace checks {
namespace root_test {
inline std::string password() {
    std::random_device entropy;
    std::string result;
    for (unsigned i = 0; i < 24; ++i)
        result +=
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789- "[entropy() % 64];
    return result;
}

inline void enroll(Guest &guest, const std::string &secret) {
    guest.challenge("enroll alice", {{"New password: ", secret}, {"Confirm password: ", secret}},
                    "alice uid=1 gid=1");
}

inline void login(Guest &guest, const std::string &name, const std::string &secret,
                  const std::string &expected) {
    guest.challenge("login " + name, {{"Password: ", secret}}, expected);
}

inline void wait_for_retry(Guest &guest) {
    const auto deadline = Clock::now() + 5s;
    while (guest.expect("accounts", "accounts initialized").contains("throttled")) {
        require(Clock::now() < deadline, "login throttle did not clear");
        poll(nullptr, 0, 50);
    }
}

inline void file_tools(Guest &guest) {
    guest.quiet("cd /home/alice");
    guest.expect("run /boot/pwd", "/home/alice\n");
    guest.quiet("ln test hard");
    guest.quiet("ln -s ./test symbolic");
    guest.expect("stat hard", "links=2 size=7");
    require(guest.command("readlink symbolic") == "./test\n", "relative link target changed");
    for (const auto *line : {"cp test hard", "cp test symbolic"})
        guest.expect(line, "error: already exists or state changed\nexit=1\n");
    guest.expect("cat test hard symbolic", "durabledurabledurable\n");

    // Replace a longer file, then use the background child's directory
    // and credentials to copy it across mounts. Check the exact extent.
    guest.quiet("write \"copy target\" old-trailing-bytes");
    guest.quiet("chmod 0644 hard");
    guest.quiet("chmod 0640 \"copy target\"");
    guest.quiet("cp hard \"copy target\"");
    guest.expect("stat \"copy target\"", "mode=0640");
    guest.expect("bg cp \"copy target\" /tmp/progress", "started pid=");
    require(progress(guest, "durable") == "durable\n", "copy retained stale bytes");
    guest.expect("stat /tmp/progress", "mode=0600");
    guest.quiet("chmod 0600 hard");
    guest.quiet("rm /tmp/progress");
    guest.quiet("rm \"copy target\"");
    guest.quiet("rm symbolic");
    guest.quiet("rm hard");
    guest.quiet("cd /");
}

inline void setup(Guest &guest, const std::string &alice, const std::string &bob) {
    guest.expect("accounts", "enrollment required");
    guest.expect("cat /boot/welcome.txt", "Welcome to xCore");
    for (const auto *line : {"write /forbidden denied", "write /tmp/forbidden denied", "hello test",
                             "crash identity", "svc stop ext2", "clock set 0"})
        guest.expect(line, "error: permission denied");
    auto oversized = alice;
    while (oversized.size() < 129)
        oversized += bob;
    oversized.resize(129);
    guest.challenge("enroll alice", {{"New password: ", oversized}}, "error: too large");
    guest.challenge("enroll alice",
                    {{"New password: ", alice}, {"Confirm password: ", bob + '\003'}},
                    "error: cancelled");
    const auto short_input = alice.substr(0, 14);
    guest.challenge("enroll alice",
                    {{"New password: ", short_input}, {"Confirm password: ", short_input}},
                    "error: invalid argument");
    guest.challenge("enroll alice", {{"New password: ", alice}, {"Confirm password: ", bob}},
                    "error: invalid argument");
    guest.expect("accounts", "enrollment required");
    enroll(guest, alice);
    guest.expect("id", "alice uid=1 gid=1 groups=1 administrator");
    guest.expect("whoami", "alice\n");
    guest.expect("idtest session", "exit=62");
    guest.expect("accesscheck", "exit=66");
    guest.expect("symlinks", "exit=53");
    relative_metadata(guest);
    guest.expect("fdtest data", "exit=47");
    guest.expect("disable alice", "error: permission denied");
    guest.challenge("useradd bob", {{"New password: ", bob}, {"Confirm password: ", bob}},
                    "account data saved");
    guest.expect("groupadd team", "account data saved");
    guest.expect("join bob alice", "account data saved");
    guest.expect("join bob team", "account data saved");
    guest.expect("join alice team", "account data saved");
    // Directory edits do not alter the active credential snapshot.
    require(guest.command("groups") == "alice\n", "membership changed before login");
    for (const auto *line : {"cat /etc/accounts", "write /etc/accounts invalid", "ls /.orphans",
                             "cat /home/bob/private", "mv /home /renamed", "run identity"})
        guest.expect(line, "error: permission denied");
    const auto top = guest.expect("ls /", "home/");
    contains(top, "boot/");
    contains(top, "tmp/");
    require(!top.contains("etc/") && !top.contains("orphans") && !top.contains("data/"),
            "private or obsolete mount visible");
    guest.quiet("umask 077");
    guest.expect("fdtest mask", "exit=49");
    guest.expect("umask", "0077");
    guest.quiet("write /home/alice/test durable");
    guest.quiet("write /tmp/secret volatile");
    for (const auto *path : {"/home/alice/test", "/tmp/secret"}) {
        guest.expect(std::string("rm ") + path + "/", "error: not a directory");
        guest.expect(std::string("cd ") + path + "/..", "error: not a directory");
    }
    guest.quiet("cd /./tmp/../tmp//");
    guest.expect("pwd", "/tmp");
    guest.quiet("cd ..");
    guest.expect("pwd", "/\n");
    guest.expect("stat /home/alice/test", "uid=1 gid=1 mode=0600");
    guest.expect("stat /tmp/secret", "uid=1 gid=1 mode=0600");
    file_tools(guest);
    guest.quiet("mkdir /projects");
    guest.quiet("chmod 3770 /projects");
    guest.quiet("write /projects/shared group");
    guest.quiet("chmod 0660 /projects/shared");
    guest.quiet("write /public read-me");
    guest.quiet("chmod 0644 /public");
    guest.quiet("sync");
}

inline void recover(Guest &guest) {
    guest.quiet("write /tmp/progress start");
    guest.quiet("write /tmp/phase A");
    const auto client = field(guest.command("bg fdtest ext2"), "started pid=");
    progress(guest, "ready");
    guest.expect("cat /home/alice/open", "error: not found");
    guest.quiet("write /home/alice/open replacement");
    guest.quiet("sync");
    for (const std::string name : {"manager", "identity", "ext2", "block"}) {
        guest.expect("crash " + name, "replacement ready");
        storage_test::running(guest, "identity");
        guest.expect("accounts", "accounts initialized");
        guest.expect("id", "alice uid=1 gid=1");
        guest.expect("cat /home/alice/open", "replacement");
        guest.expect("ps", std::to_string(client) + "  fdtest  app");
    }
    guest.quiet("write /tmp/phase B");
    progress(guest, "passed");
    guest.quiet("rm /home/alice/open");
    guest.quiet("rm /tmp/phase");
    guest.quiet("sync");
    const auto before = guest.command("df");
    guest.expect("fdtest lost", "fault vector=6");
    const auto end = Clock::now() + 5s;
    for (;;) {
        const auto after = guest.command("df");
        if (field(after, "free_blocks=") == field(before, "free_blocks=") &&
            field(after, "free_inodes=") == field(before, "free_inodes="))
            break;
        require(Clock::now() < end, "ext2 retained files after process death\n" + before + after);
        poll(nullptr, 0, 10);
    }
    guest.quiet("sync");
}

inline void switch_user(Guest &guest, const std::string &alice, const std::string &next,
                        const std::string &bob) {
    guest.challenge("passwd",
                    {{"Password: ", alice}, {"New password: ", next}, {"Confirm password: ", next}},
                    "account data saved");
    guest.quiet("write /tmp/progress start");
    guest.quiet("chmod 0644 /tmp/progress");
    guest.quiet("cd /home/alice");
    guest.expect("bg idtest revoked", "started pid=");
    progress(guest, "ready");
    guest.expect("logout", "logged out");
    guest.expect("id", "no active session");
    guest.expect("pwd", "/\n");
    guest.expect("enroll eve", "already enrolled");
    login(guest, "bob", bob, "bob uid=2 gid=2 groups=2,1,3");
    progress(guest, "revoked");
    guest.expect("whoami", "bob\n");
    guest.expect("id", "bob uid=2 gid=2 groups=2,1,3\n");
    guest.expect("groups", "bob alice team\n");
    guest.expect("idtest session", "exit=62");
    guest.expect("accesscheck", "exit=66");
    guest.expect("umask", "0022");
    for (const auto *line :
         {"cd /home/alice", "cat /home/alice/../../public", "cat /home/alice/test",
          "cat /tmp/secret", "rm /tmp/secret", "rm /projects/shared", "chmod 0777 /projects",
          "write /public denied", "groupadd forged", "useradd eve", "disable alice",
          "svc stop identity", "crash manager"})
        guest.expect(line, "error: permission denied");
    guest.expect("cat /public", "read-me");
    guest.quiet("write /home/bob/test personal");
    guest.quiet("append /projects/shared -edited");
    guest.quiet("mkdir /projects/bob");
    guest.expect("stat /projects/bob", "uid=2 gid=1 mode=2755");
    guest.quiet("write /projects/bob/record owned");
    guest.expect("stat /projects/bob/record", "uid=2 gid=1 mode=0644");
    guest.quiet("sync");
    guest.expect("logout", "logged out");
}

inline void audit(const Config &config, const RootDisk &disk, const std::string &action) {
    Child tool;
    const auto helper =
        config.firmware_config.parent_path().parent_path() / "tests/qemu/root_disk.py";
    tool.start({"python3", "-B", helper, disk.path(), action});
    require(tool.exited(20s), "failed root disk check " + action);
}

inline void switch_esp(const Config &config, const RootDisk &disk) {
    const auto esp = disk.path().parent_path() / "efi.img";
    Child tool;
    tool.start({config.dir / "mkimage", "esp", esp, config.dir / "xcore.efi"});
    require(tool.exited(15s), "package single-file EFI test volume");
    disk.refresh(esp);
    fs::remove(esp);
    audit(config, disk, "refresh");
}

inline void faults(const Config &config, const RootDisk &disk, const std::string &alice) {
    const auto copy = disk.path().parent_path() / "fault.img";
    for (const std::string fault : {"missing", "corrupt", "dirty"}) {
        if (fault == "dirty") {
            require(fs::copy_file(disk.path(), copy), "copy test disk");
            Guest guest(config, "-power-loss", copy);
            guest.boot();
            storage_test::running(guest, "identity");
            login(guest, "alice", alice, "alice uid=1 gid=1");
            guest.quiet("write /home/alice/pending interrupted");
            guest.expect("df", "ext2 writable dirty");
            // Immediate guest termination skips all shutdown checkpoints.
        }
        audit(config, disk, fault);
        {
            Guest guest(config, "-" + fault, copy);
            guest.boot();
            storage_test::running(guest, "ext2");
            guest.expect("df", fault == "dirty" ? "ext2 read-only dirty" : "ext2 writable clean");
            const auto end = Clock::now() + 10s;
            for (;;) {
                auto unit = guest.command("svc status identity");
                require(!unit.contains("service  running"), "unexpected identity admission");
                if (unit.contains("service  failed"))
                    break;
                require(Clock::now() < end, "invalid account store did not stop issuer");
                poll(nullptr, 0, 35);
            }
            guest.expect("enroll replacement", "error:");
            guest.expect("write /home/alice/test denied", "error: permission denied");
            guest.expect("id", "no active session");
            guest.expect("cat /boot/welcome.txt", "Welcome to xCore");
            guest.shutdown();
        }
        audit(config, disk, "unchanged");
        fs::remove(copy);
    }
    fs::remove(disk.path().parent_path() / "sectors");
}
} // namespace root_test

inline void root_io(const Config &config) {
    RootDisk disk(config, config.path(".img"));
    {
        Guest guest(config, "", disk.path());
        guest.boot();
        storage_test::running(guest, "identity");
        const auto password = root_test::password();
        const auto start = Clock::now();
        root_test::enroll(guest, password);
        const auto registered = Clock::now();
        guest.expect("logout", "logged out");
        const auto before = Clock::now();
        root_test::login(guest, "alice", password, "alice uid=1 gid=1");
        const auto login = Clock::now();
        std::cout << "serial wall time in microseconds, enrollment=" << (registered - start) / 1us
                  << " login=" << (login - before) / 1us << '\n';
        const auto volume = guest.command("df");
        std::string baseline;
        for (const auto *order : {"warm", "first", "second"}) {
            guest.expect(std::string("rootio ") + order, "ROOT IO PASS");
            guest.quiet("sync");
            require(guest.command("df") == volume, "root I/O leaked blocks or inodes");
            const auto limit = Clock::now() + 3s;
            for (;;) {
                const auto stats = guest.command("stats");
                if (!field(stats, "in_flight=")) {
                    if (baseline.empty())
                        baseline = stats;
                    bool same = true;
                    for (const auto *name : {"processes=", "threads=", "regions=", "handles="})
                        same &= field(stats, name) == field(baseline, name);
                    if (same)
                        break;
                }
                require(Clock::now() < limit, "root I/O retained resources\n" + baseline + stats);
                poll(nullptr, 0, 10);
            }
        }
        guest.shutdown();
    }
    disk.finish();
}

inline void interrupted_accounts(const Config &config) {
    using namespace root_test;
    RootDisk disk(config, config.path(".img"));
    const auto secret = password();
    {
        Guest guest(config, "", disk.path());
        guest.boot();
        auto issuer = storage_test::running(guest, "identity");
        const auto replacement = [&] {
            const auto current = storage_test::running(guest, "identity");
            require(current != issuer, "interrupted issuer did not exit");
            issuer = current;
            guest.expect("accounts", "accounts initialized");
        };
        const auto *lost = "account request interrupted, check accounts and id";
        guest.challenge("enroll owner",
                        {{"New password: ", secret}, {"Confirm password: ", secret}}, lost);
        replacement();
        guest.expect("id", "no active session");
        guest.expect("enroll second", "already enrolled");
        login(guest, "owner", secret, "owner uid=1 gid=1");
        guest.expect("stat /home/owner", "uid=1 gid=1 mode=0700");
        guest.expect("groupadd pending", lost);
        replacement();
        guest.expect("id", "owner uid=1 gid=1");
        guest.expect("groupadd committed", lost);
        replacement();
        guest.expect("id", "owner uid=1 gid=1");
        guest.shutdown();
    }
    // A fresh issuer on the normal ESP sees exactly the committed edits.
    disk.refresh(config.dir / "xcore.img");
    {
        Guest guest(config, "-clean", disk.path());
        guest.boot();
        storage_test::running(guest, "identity");
        login(guest, "owner", secret, "owner uid=1 gid=1");
        guest.expect("groupadd committed", "error: already exists");
        guest.expect("groupadd pending", "account data saved");
        guest.shutdown();
    }
    disk.finish();
}

inline void root_volume(const Config &config) {
    using namespace root_test;
    RootDisk disk(config, config.path(".img"));
    const auto alice = password(), bob = password(), next = password();
    audit(config, disk, "start");
    {
        Guest guest(config, "", disk.path());
        guest.boot();
        storage_test::running(guest, "ext2");
        guest.expect("df", "ext2 writable clean");
        storage_test::running(guest, "identity");
        setup(guest, alice, bob);
        guest.quiet("cp /boot/LICENSE /home/alice/license");
        require(guest.command("cat /home/alice/license") == Fixtures{}.text(config, "LICENSE"),
                "cross-page archive copy on ext2");
        guest.quiet("touch /tmp/empty");
        guest.expect("stat /home/alice/license", "mode=0400");
        guest.expect("cp /tmp/empty /home/alice/license", "error: permission denied");
        guest.quiet("chmod 0600 /home/alice/license");
        guest.quiet("cp /tmp/empty /home/alice/license");
        guest.expect("stat /home/alice/license", "size=0");
        guest.quiet("rm /tmp/empty");
        guest.quiet("rm /home/alice/license");
        recover(guest);
        guest.quiet("write /tmp/progress start");
        guest.expect("bg idtest revoked", "started pid=");
        progress(guest, "ready");
        guest.expect("crash identity", "replacement ready");
        guest.expect("crash shell", "Type 'help' for commands.");
        guest.expect("id", "no active session");
        const auto stop = Clock::now() + 4s;
        while (guest.command("ps").contains("idtest  app")) {
            require(Clock::now() < stop, "logout watch lost across issuer replacement");
            poll(nullptr, 0, 10);
        }
        login(guest, "alice", alice, "alice uid=1 gid=1");
        progress(guest, "revoked");
        switch_user(guest, alice, next, bob);
        guest.shutdown();
    }
    disk.check();
    audit(config, disk, "check");
    switch_esp(config, disk);
    {
        Guest guest(config, "-reboot", disk.path());
        guest.boot();
        storage_test::running(guest, "identity");
        guest.expect("accounts", "accounts initialized");
        login(guest, "absent", alice, "error: permission denied");
        guest.expect("login alice", "authentication throttled");
        wait_for_retry(guest);
        login(guest, "alice", alice, "error: permission denied");
        guest.expect("login alice", "authentication throttled");
        wait_for_retry(guest);
        login(guest, "alice", next, "alice uid=1 gid=1 groups=1,3 administrator");
        guest.expect("groups", "alice team\n");
        guest.expect("cat /home/alice/test", "durable");
        guest.expect("cat /tmp/secret", "error: not found");
        guest.expect("cat /projects/shared", "group-edited");
        guest.expect("cat /projects/bob/record", "owned");
        guest.expect("cat /home/bob/test", "error: permission denied");
        guest.expect("disable bob", "account data saved");
        guest.expect("crash identity", "replacement ready");
        guest.expect("logout", "logged out");
        login(guest, "bob", bob, "error: permission denied");
        guest.shutdown();
    }
    audit(config, disk, "check");
    faults(config, disk, next);
    disk.finish();
}
} // namespace checks
