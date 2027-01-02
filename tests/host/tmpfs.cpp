#include "services/tmpfs/request.hpp"
#include "client/files.hpp"
#include "sparse.hpp"
#include "../../tools/archive.hpp"
#include <iostream>
#include <vector>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace services;

void check(bool pass, const char *reason) {
    if (!pass)
        throw std::runtime_error(reason);
}

const auto bytes = [] {
    packing::Files files{{"notice", {'b', 'o', 'o', 't'}}};
    for (unsigned i = 0; i < 257; ++i)
        files.emplace("z" + std::to_string(i + 1000), packing::Buffer{'v'});
    return packing::encode(files);
}();
const auto archive = boot::Archive::view({bytes.data(), bytes.size()});

constexpr identity::Credentials author{.uid = 101, .gid = 15};

class Client {
    fs::Tree &tree_;
    fs::FileSystem files_;

  public:
    explicit Client(fs::Tree &tree) : tree_(tree), files_(tree, archive, author) {}

    Message send(FileOp op, const std::string &path, Status expected = Status::ok,
                 std::string_view data = {}, u64 offset = 0) {
        auto msg = message(op);
        check(copy_string(msg.text, fs::path_size, path.c_str()), "test path overflow");
        check(data.size() <= fs::payload, "test payload overflow");
        msg.length = data.size();
        if (msg.length)
            memcpy(msg.text + fs::path_size, data.data(), msg.length);
        msg.args[0] = offset;
        const auto response = fs::handle(files_, msg);
        tree_.collect([](u64) { return false; });
        const auto status = response ? Status::ok : response.error();
        if (status != expected)
            throw std::runtime_error(path + " returned " + describe(status) + ", expected " +
                                     describe(expected));
        return response.value_or(Message{});
    }

    std::string read(const std::string &path) {
        std::string contents;
        for (;;) {
            auto part = send(FileOp::read, path, Status::ok, {}, contents.size());
            check(part.length <= abi::max_text, "long read response");
            contents.append(part.text, part.length);
            if (part.length < abi::max_text)
                return contents;
        }
    }
};

fs::Tree mount(fs::Volume &store) {
    auto tree = fs::Tree::attach(store.memory);
    check(tree.has_value(), "attach");
    return std::move(*tree);
}

void paths() {
    fs::Volume store;
    auto tree = mount(store);
    Client client(tree);
    auto info = client.send(FileOp::stat, "/tmp");
    const auto entry = fs::decode_entry(info);
    check(entry && entry->directory && equal(entry->name, "tmp"), "directory stat");
    check(!fs::decode_entry({}), "empty stat");
    info.text[info.length] = 'x';
    check(!fs::decode_entry(info), "unterminated stat");
    info.length = abi::max_text;
    check(!fs::decode_entry(info), "oversized stat");
    const auto end = fs::decode_listing({}, 3);
    check(end && !end->count && !end->next, "end of directory");
    check(client.read("/boot/notice") == "boot", "archive read");
    check(client.read("/boot/z1063") == "v" && client.read("/boot/z1256") == "v",
          "archive entry collided with a RAM slot or the missing sentinel");
    auto high = fs::decode_listing(client.send(FileOp::list, "/boot", Status::ok, {}, 257), 257);
    check(high && high->count == 1 && !high->next && equal(high->rows[0].name, "z1256"),
          "high archive cursor");
    auto packet = client.send(FileOp::list, "/boot");
    const auto page = fs::decode_listing(packet, 0);
    check(page && page->count == fs::entries_per_reply && page->next == page->count &&
              !page->rows[0].directory && page->rows[0].size == 4 &&
              equal(page->rows[0].name, "notice"),
          "archive listing");
    check(!fs::decode_listing(packet, page->next), "non-progressing cursor");
    packet.length = abi::max_text + 1;
    check(!fs::decode_listing(packet, 0), "oversized listing");
    packet.length = sizeof(fs::Entry) - 1;
    check(!fs::decode_listing(packet, 0), "incomplete directory entry");
    packet.length = sizeof(fs::Entry);
    memset(packet.text, 1, packet.length);
    check(!fs::decode_listing(packet, 0), "unterminated name");
    check(!client.send(FileOp::list, "/boot", Status::ok, {}, forever).length, "archive end");
    for (auto op : {FileOp::append, FileOp::write, FileOp::create, FileOp::mkdir, FileOp::rmdir})
        for (auto path : {"/", "/boot", "/tmp", "/boot/notice", "/boot/new"})
            client.send(op, path, Status::read_only);
    for (auto path : {"/", "/boot", "/tmp"})
        client.send(FileOp::remove, path, Status::is_directory);
    for (auto path : {"/boot/notice", "/boot/new"})
        client.send(FileOp::remove, path, Status::read_only);
    check(client.read("/boot/notice") == "boot", "archive changed");
    for (auto path : {"", "path"})
        client.send(FileOp::create, path, Status::invalid);
    for (auto path : {"//", "/.", "/tmp/..", "/tmp//.", "/tmp/"})
        client.send(FileOp::create, path, Status::read_only);
    client.send(FileOp::create, "/tmp/absent/", Status::not_directory);
    client.send(FileOp::write, "/tmp/absent/", Status::not_directory);
    client.send(FileOp::stat, "/tmp/absent", Status::missing);
    client.send(FileOp::write, "/unknown/leaf", Status::missing);
    client.send(FileOp::write, "/boot/notice/new", Status::not_directory);
    client.send(FileOp::mkdir, "/tmp/x", Status::invalid, "data");
    client.send(FileOp::mkdir, "/tmp//x/");
    const auto cwd = client.send(FileOp::enter, "//tmp/x/.././x/");
    check(cwd.length == 6 && equal(cwd.text, "/tmp/x"), "checked directory walk");
    client.send(FileOp::rmdir, "/tmp/x/.", Status::read_only);
    client.send(FileOp::create, "/tmp//x/./check");
    client.send(FileOp::remove, "/tmp/x/check/", Status::not_directory);
    client.send(FileOp::stat, "/tmp/x/check/..", Status::not_directory);
    client.send(FileOp::remove, "/tmp/x/../x/check");
    client.send(FileOp::mkdir, "/tmp/x", Status::conflict);
    client.send(FileOp::write, "/tmp/x", Status::is_directory);
    client.send(FileOp::read, "/tmp/x", Status::is_directory);
    client.send(FileOp::remove, "/tmp/x", Status::is_directory);
    const auto full = "/tmp/x/" + std::string(fs::name_size - 1, 'a');
    client.send(FileOp::create, full + "b", Status::too_large);
    client.send(FileOp::append, full, Status::ok, "abc");
    client.send(FileOp::create, full);
    check(client.read(full) == "abc", "touch truncated file");
    client.send(FileOp::list, full, Status::not_directory);
    client.send(FileOp::rmdir, full, Status::not_directory);
    client.send(FileOp::rmdir, "/tmp/x", Status::not_empty);
    client.send(FileOp::remove, full, Status::invalid, "data");
    client.send(FileOp::remove, full);
    client.send(FileOp::remove, full, Status::missing);
    const auto empty = client.send(FileOp::create, "/tmp/x/a");
    const Message zero{};
    check(memcmp(&empty, &zero, sizeof(empty)) == 0, "edit returned nonempty payload");
    const auto short_name = client.send(FileOp::stat, "/tmp/x/a");
    check(short_name.length == 1 && short_name.text[0] == 'a', "short name after reuse");
    for (usize i = short_name.length; i < sizeof(short_name.text); ++i)
        check(!short_name.text[i], "stale name bytes in reply");
    client.send(FileOp::stat, full, Status::missing);
    client.send(FileOp::remove, "/tmp/x/a");
    client.send(FileOp::rmdir, "/tmp/x");

    fs::FileSystem files(tree, archive, author);
    auto request = message(FileOp::write);
    copy_string(request.text, fs::path_size, "/tmp/short");
    request.length = fs::payload + 1;
    check(fs::handle(files, request) == std::unexpected(Status::too_large),
          "oversized wire request");
    request.length = 0;
    memset(request.text + 1, 'a', fs::path_size - 1);
    check(fs::handle(files, request) == std::unexpected(Status::invalid), "unterminated path");
    client.send(FileOp::read, "/tmp/short", Status::missing);
}

void growth() {
    fs::Volume store(1u << 18);
    auto tree = mount(store);
    Client client(tree);
    check(store.pages.size() == 2, "format touched sparse payload");
    std::set<std::string> names;
    for (unsigned i = 0; i < 2049; ++i) {
        const auto name = std::to_string((i * 101) % 2049);
        client.send(FileOp::create, "/tmp/" + name);
        names.insert(name);
    }
    check(store.pages.size() > 2 && store.pages.size() < names.size(), "packed inode growth");
    client.send(FileOp::mkdir, "/tmp/nested");
    client.send(FileOp::remove, "/tmp/1");
    names.erase("1");
    names.insert("nested");
    client.send(FileOp::write, "/tmp/nested/child", Status::ok, "first");

    fs::Volume restarted(store);
    auto recovered = mount(restarted);
    Client active(recovered);
    check(active.read("/tmp/nested/child") == "first", "physical parent order");
    auto next = names.begin();
    u64 cursor = 0;
    do {
        const auto page =
            fs::decode_listing(active.send(FileOp::list, "/tmp", Status::ok, {}, cursor), cursor);
        check(bool(page), "directory page");
        for (usize i = 0; i < page->count; ++i) {
            check(next != names.end() && *next == page->rows[i].name, "directory order");
            ++next;
        }
        cursor = page->next;
    } while (cursor);
    check(next == names.end(), "omitted directory entry");
    check(!active.send(FileOp::list, "/tmp", Status::ok, {}, forever).length, "large cursor");
    active.send(FileOp::remove, "/tmp/nested/child");
    active.send(FileOp::rmdir, "/tmp/nested");
    for (unsigned i = 0; i < 2049; ++i) {
        const auto id = (i * 19) % 2049;
        if (id != 1)
            active.send(FileOp::remove, "/tmp/" + std::to_string(id));
    }
    check(restarted.pages.size() == 2, "slab reclamation");
}

auto save(fs::FileKey &key) {
    return [&key](fs::FileKey supplied) {
        key = supplied;
        return Status::ok;
    };
}

std::string slice(fs::FileSystem &files, fs::FileKey key, usize offset, usize count) {
    std::string bytes(count, '?');
    const auto n = files.read_at(key, offset, reinterpret_cast<u8 *>(bytes.data()), count);
    check(n && *n <= count, "leased read");
    bytes.resize(*n);
    return bytes;
}

void objects() {
    using namespace fs;
    Volume store;
    auto tree = mount(store);
    FileSystem files(tree, archive, author);
    FileKey old{}, other{}, fresh{};
    auto refused = [](FileKey) { return Status::denied; };
    check(files.open("/boot/z1256", readable, save(old)).has_value() && old.archived() &&
              files.clear(old) == Status::denied && slice(files, old, 0, 1) == "v",
          "archive lease");
    check(files.open("/boot/z1256", writable, save(old)) == std::unexpected(Status::read_only),
          "archive write");
    check(files.open("/tmp/log", access_mask | create, refused) ==
                  std::unexpected(Status::denied) &&
              !files.inspect("/tmp/log"),
          "unbound open published");
    const auto created = files.open("/tmp/log", access_mask | create, save(old));
    check(created && created->object == old.id() && !created->size &&
              created->permissions == 0644 &&
              files.open("/tmp/log", writable | create | exclusive, save(fresh)) ==
                  std::unexpected(Status::conflict),
          "exclusive create");
    const u8 value[] = {1, 0, 3, 4};
    const auto write = files.write_at(old, 2, {value, sizeof(value)}, false);
    check(write && write->offset == 2 && write->count == 4 &&
              slice(files, old, 0, 8) == std::string("\0\0\1\0\3\4", 6),
          "zero gap");
    check(files.open("/tmp/log", writable | Open::truncate, refused) ==
                  std::unexpected(Status::denied) &&
              files.extent(old) == 6,
          "failed open truncated");
    const auto view = files.open("/tmp/log", readable, save(fresh));
    check(view && view->object == created->object && view->size == 6 && created->size == 0 &&
              files.clear(fresh) == Status::denied && files.extent(old) == 6,
          "read grant cleared data");
    check(files.open("/tmp/next", writable | create, save(other)).has_value() &&
              files.rename("/tmp/log", "/tmp/next") == Status::ok && !files.inspect("/tmp/log") &&
              files.inspect("/tmp/next")->length == 6 && files.extent(other) == 0,
          "rename with live victim");
    const auto append = files.write_at(other, 99, {value, 1}, true);
    check(append && !append->offset && files.extent(other) == 1, "replaced victim");
    check(files.clear(other) == Status::ok && files.extent(other) == 0 &&
              files.inspect("/tmp/next")->length == 6,
          "clear must follow the writable lease after replacement");
    check(files.remove("/tmp/next") == Status::ok &&
              files.open("/tmp/next", readable | create, save(fresh)).has_value() &&
              files.extent(fresh) == 0 && files.extent(old) == 6,
          "open unlink recreate");
    check(files.write_at(fresh, 0, {value, 4}, false) == std::unexpected(Status::denied),
          "read-only lease");
    auto recovered = mount(store);
    FileSystem active(recovered, archive, author);
    unsigned seen = 0;
    recovered.collect([&](u64 id) {
        ++seen;
        return id == old.id();
    });
    check(seen == 2 && active.extent(old) == 6 &&
              active.extent(other) == std::unexpected(Status::missing),
          "orphan collection");
    recovered.collect([](u64) { return false; });
    FileKey reused{};
    check(active.open("/tmp/new", access_mask | create, save(reused)).has_value() &&
              old.id() != reused.id() && active.extent(old) == std::unexpected(Status::missing) &&
              active.clear(old) == Status::missing,
          "stale identity");
    check(active.create("/tmp/a", Type::directory) == Status::ok &&
              active.create("/tmp/a/child", Type::directory) == Status::ok &&
              active.rename("/tmp/a", "/tmp/a/child/nested") == Status::invalid &&
              active.rename("/tmp/a", "/tmp/new") == Status::not_directory &&
              active.rename("/tmp/new", "/tmp/a") == Status::is_directory &&
              active.rename("/tmp/a/child", "/tmp/a") == Status::not_empty &&
              active.rename("/tmp/a", "/moved") == Status::denied &&
              active.create("/tmp/new-parent", Type::directory) == Status::ok &&
              active.rename("/tmp/a", "/tmp/new-parent/moved") == Status::ok &&
              active.inspect("/tmp/new-parent/moved/child") &&
              active.attributes("/tmp/new-parent")->links == 3 &&
              active.attributes("/tmp")->links == 3,
          "directory moves");
}

void permissions() {
    using namespace fs;
    constexpr u32 groups[]{author.gid};
    const identity::Credentials member{.uid = 202, .gid = 27, .groups = groups, .count = 1};
    const identity::Credentials outsider{.uid = 303, .gid = 31, .administrator = true};
    const identity::Credentials zero{.uid = 0, .gid = 0};
    Volume store;
    auto tree = mount(store);
    FileSystem alice(tree, archive, author), bob(tree, archive, member),
        other(tree, archive, outsider), system(tree, archive, zero);

    auto request = message(FileOp::open);
    request.args[1] = readable;
    copy_string(request.text, path_size, "/boot/notice");
    check(public_archive(request), "unassigned boot read");
    request.args[1] |= writable;
    check(!public_archive(request), "unassigned boot write");
    request.op = u32(FileOp::read);
    copy_string(request.text, path_size, "/booted");
    check(!public_archive(request), "boot prefix escaped");
    copy_string(request.text, path_size, "/boot/./..//tmp/user");
    check(!public_archive(request), "boot parent escaped");
    copy_string(request.text, path_size, "/tmp/user");
    check(!public_archive(request), "anonymous tmpfs access with active sessions");
    check(alice.attributes("/")->links == 4 && alice.attributes("/tmp")->mode == 0041777 &&
              alice.attributes("/boot/notice")->mode == 0100444 &&
              alice.chmod("/boot/notice", 0777) == Status::read_only,
          "immutable roots");

    request = message(FileOp::mkdir);
    copy_string(request.text, path_size, "/tmp/group");
    request.args[0] = with_mode(0, 0700);
    check(handle(alice, request) && alice.attributes("/tmp/group")->mode == 0040700 &&
              bob.inspect("/tmp/group/hidden") == std::unexpected(Status::denied) &&
              bob.inspect("/tmp/group/../") == std::unexpected(Status::denied),
          "search permission before lookup");
    request.op = u32(FileOp::chmod);
    request.args[0] = 03770;
    check(handle(bob, request) == std::unexpected(Status::denied) && handle(alice, request),
          "owner controls permissions");
    request.op = u32(FileOp::lstat);
    request.args[0] = 0;
    const auto stat = handle(alice, request);
    Metadata record{};
    check(stat && stat->length == sizeof(record), "metadata reply size");
    memcpy(&record, stat->text, sizeof(record));
    check(record.uid == author.uid && record.gid == author.gid && record.mode == 0043770,
          "wire ownership");

    FileKey key{}, denied{};
    constexpr auto options = access_mask | Open::create;
    constexpr auto name = "/tmp/group/data";
    check(alice.open("/tmp/zero", with_mode(options, 0), save(key)).has_value() &&
              alice.attributes(key)->mode == 0100000 &&
              alice.open("/tmp/zero", readable, save(denied)) == std::unexpected(Status::denied) &&
              alice.chmod("/tmp/zero", 04000) == Status::unsupported &&
              alice.create("/tmp/bad", Type::directory, 0777) == Status::invalid &&
              !alice.inspect("/tmp/bad"),
          "explicit mode zero and invalid mode inputs");
    check(alice.open(name, with_mode(options, 0640), save(key)).has_value() &&
              bob.open(name, readable, save(denied)).has_value(),
          "supplementary group read");
    denied = {};
    const u8 byte = 'x';
    check(alice.write_at(key, block_size * 7, {&byte, 1}, false).has_value() &&
              bob.open(name, writable | Open::truncate, save(denied)) ==
                  std::unexpected(Status::denied) &&
              !denied.value && alice.extent(key) == block_size * 7 + 1 &&
              bob.write(name, {&byte, 1}, Write::replace) == Status::denied &&
              bob.remove(name) == Status::denied &&
              other.inspect(name) == std::unexpected(Status::denied) &&
              system.inspect(name) == std::unexpected(Status::denied),
          "denial before truncation, binding or modification");
    check(alice.chmod(name, 0060) == Status::ok &&
              alice.open(name, readable, save(denied)) == std::unexpected(Status::denied) &&
              alice.chmod(name, 0) == Status::ok &&
              bob.open(name, readable, save(denied)) == std::unexpected(Status::denied),
          "owner permissions take precedence over group");
    check(bob.create("/tmp/group/nested", Type::directory) == Status::ok &&
              bob.attributes("/tmp/group/nested")->gid == author.gid &&
              bob.attributes("/tmp/group/nested")->mode == 0042755 &&
              bob.create("/tmp/group/nested/a", Type::file) == Status::ok &&
              bob.attributes("/tmp/group/nested/a")->gid == author.gid,
          "directory group inheritance");
    check(alice.chmod("/tmp/group", 03170) == Status::ok &&
              alice.list("/tmp/group", 0, [](View, u64) { return true; }) == Status::denied &&
              alice.create("/tmp/group/new", Type::file) == Status::denied &&
              alice.chmod("/tmp/group", 03770) == Status::ok,
          "directory read and write independent of search");
    check(bob.create("/tmp/other", Type::file) == Status::ok &&
              bob.rename("/tmp/other", name) == Status::denied && bob.inspect("/tmp/other") &&
              alice.rename("/tmp/other", "/tmp/moved") == Status::denied &&
              alice.remove("/tmp/other") == Status::denied,
          "sticky checks at both ends");
    check(alice.remove(name) == Status::ok && !alice.inspect(name), "owner unlink");
    auto restored = mount(store);
    FileSystem after(restored, archive, outsider);
    const auto metadata = after.attributes(key);
    check(metadata && metadata->inode == key.id() && metadata->uid == author.uid &&
              metadata->mode == 0100000 && metadata->links == 0 &&
              metadata->blocks == page_size / 512 && slice(after, key, block_size * 7, 1) == "x" &&
              after.write_at(key, 0, {&byte, 1}, false).has_value() &&
              after.inspect("/tmp/group/nested") == std::unexpected(Status::denied),
          "open description survives chmod, switch, unlink and restart");
    restored.collect([](u64) { return false; });
    check(after.attributes(key) == std::unexpected(Status::missing), "retired descriptor metadata");
}

void sparse() {
    using namespace fs;
    Volume store;
    auto tree = mount(store);
    FileSystem files(tree, archive, author);
    FileKey key{};
    check(files.open("/tmp/file", access_mask | create, save(key)).has_value(), "large file");
    std::string model(7 * page_size + 257, 0);
    for (usize i = 0; i < model.size(); ++i)
        model[i] = char(i);
    auto call = message(FileOp::write_at);
    call.args[2] = model.size();
    check(!transfer(files, key, call), "missing transfer grant");
    check(!transfer(files, key, call, {model.data(), model.size() - 1}), "short grant");
    auto result = transfer(files, key, call, {model.data(), model.size()});
    check(result && result->args[0] == model.size(), "page-spanning write");
    const auto high = store.pages.size();
    constexpr u8 patch[] = {1, 2, 0, 4, 5};
    for (usize at = block_size - 2; at < model.size(); at += block_size) {
        check(bool(files.write_at(key, at, {patch, sizeof(patch)}, false)), "cross-block edit");
        memcpy(model.data() + at, patch, sizeof(patch));
    }
    check(store.pages.size() == high && slice(files, key, 0, model.size()) == model &&
              Client(tree).read("/tmp/file") == model,
          "overwrite changed unrelated bytes");

    constexpr u64 far = (u64{1} << 42) + 13;
    check(files.write_at(key, far, {patch, sizeof(patch)}, false).has_value() &&
              files.extent(key) == far + sizeof(patch) && store.pages.size() == high + 1,
          "sparse growth");
    check(!files.write_at(key, INT64_MAX, {patch, 1}, false), "signed file position overflow");
    Volume copy(store);
    auto restored = mount(copy);
    FileSystem active(restored, archive, author);
    const auto tail = slice(active, key, far - 100, 120);
    check(tail.size() == 105 && tail.substr(0, 100) == std::string(100, 0) &&
              !memcmp(tail.data() + 100, patch, sizeof(patch)) &&
              slice(active, key, 0, model.size()) == model,
          "hole and payload after restart");
    check(active.open("/tmp/file", writable | Open::truncate, save(key)).has_value() &&
              active.extent(key) == 0 && copy.pages.size() == 2,
          "truncate returned blocks");
}

void rollback() {
    using namespace fs;
    Volume store(6);
    store.allowance = 1;
    check(Tree::attach(store.memory) == std::unexpected(Status::no_memory),
          "initial allocation fault");
    store.allowance = -1;
    auto tree = mount(store);
    Client client(tree);
    client.send(FileOp::write, "/tmp/original", Status::ok, "preserved");
    FileSystem files(tree, archive, author);
    FileKey key{};
    check(files.open("/tmp/original", access_mask, save(key)).has_value(), "open original");
    const auto before = store.pages;
    std::vector<u8> value(block_size * 4, 17);
    for (int allowed = 0; allowed < 3; ++allowed) {
        store.allowance = allowed;
        check(files.write_at(key, 0, {value.data(), 3 * block_size}, false) ==
                      std::unexpected(Status::no_memory) &&
                  store.pages == before && client.read("/tmp/original") == "preserved",
              "failed write rollback");
    }
    store.allowance = -1;
    check(files.write_at(key, 0, {value.data(), value.size()}, false) ==
                  std::unexpected(Status::limit) &&
              store.pages == before && client.read("/tmp/original") == "preserved",
          "budget rollback");
    store.fail_scan = true;
    check(Tree::attach(store.memory) == std::unexpected(Status::no_memory), "scan failure lost");
    store.fail_scan = false;
    auto restored = mount(store);
    check(Client(restored).read("/tmp/original") == "preserved", "failed write survived restart");
}

void replay() {
    using namespace fs;
    Volume base;
    auto original = mount(base);
    FileSystem files(original, archive, author);
    FileKey source{}, victim{};
    check(files.open("/tmp/first", access_mask | create, save(source)).has_value() &&
              files.open("/tmp/next", access_mask | create, save(victim)).has_value(),
          "replay setup");
    Client(original).send(FileOp::write, "/tmp/first", Status::ok, "old data");
    const auto from = base.ref(original.find(source.id()));
    const auto to = base.ref(original.find(victim.id()));
    for (const auto published : {false, true}) {
        Volume copy(base);
        auto &edit = copy.at<fs::Super>(0).edit;
        auto &record = copy.at<Inode>(from).record;
        edit.record = record;
        edit.record.owner.mode = 0600;
        edit.victim = 0;
        if (published) {
            copy.at<fs::Super>(0).publish(from);
            record.owner = {};
        }
        auto tree = mount(copy);
        const auto info = FileSystem(tree, archive, author).attributes(source);
        check(info && info->uid == author.uid && info->gid == author.gid &&
                  info->mode == (published ? 0100600u : 0100644u) && !edit.source,
              "interrupted chmod replay");
    }
    for (unsigned stage = 0; stage < 4; ++stage) {
        Volume copy(base);
        auto &edit = copy.at<fs::Super>(0).edit;
        auto &record = copy.at<Inode>(from).record;
        edit.record = record;
        edit.victim = to;
        edit.record.size = 4;
        memcpy(edit.record.name, "next", 5);
        if (stage)
            copy.at<fs::Super>(0).publish(from);
        if (stage >= 2) {
            copy.at<Inode>(to).record.remove();
            memcpy(record.name, "ne", 2);
        }
        if (stage == 3)
            record = edit.record;
        for (int repeat = 0; repeat < 2; ++repeat) {
            auto tree = mount(copy);
            FileSystem active(tree, archive, author);
            check(active.inspect(stage ? "/tmp/next" : "/tmp/first")->length == 8 &&
                      active.extent(victim) == 0 && !edit.source,
                  "rename replay");
        }
    }
    for (unsigned stage = 0; stage < 4; ++stage) {
        Volume copy(base);
        const auto offset = copy.memory.bytes - page_size;
        check(copy.memory.populate(offset) == Status::ok, "staged page");
        auto &page = copy.at<Page>(offset);
        auto &record = copy.at<Inode>(from).record;
        auto &edit = copy.at<fs::Super>(0).edit;
        edit.record = record;
        ++edit.record.revision;
        page.data.block = {source.id(), 0, edit.record.revision, {}};
        memcpy(page.data.bytes, "new data", 8);
        if (stage)
            page.header.publish(Header::data);
        if (stage == 2)
            copy.at<fs::Super>(0).publish(from);
        if (stage == 3)
            record = edit.record;
        auto restored = mount(copy);
        check(copy.pages.size() == base.pages.size() &&
                  Client(restored).read("/tmp/first") == (stage < 2 ? "old data" : "new data"),
              "interrupted page publication");
    }
}

void validation() {
    using namespace fs;
    Volume base;
    check(!Tree::attach({nullptr, base.memory.bytes}), "null volume");
    check(!Tree::attach({base.memory.base, page_size}), "short volume");
    check(!Tree::attach({base.memory.base + 1, base.memory.bytes}), "unaligned volume");
    auto tree = mount(base);
    FileSystem files(tree, archive, author);
    check(files.create("/tmp/d", Type::directory) == Status::ok &&
              files.create("/tmp/d/a", Type::file) == Status::ok,
          "validation setup");
    const auto first = base.ref(tree.find(4)), second = base.ref(tree.find(5));
    auto reject = [&](auto damage) {
        Volume disk(base);
        auto &a = disk.at<Inode>(first).record;
        auto &b = disk.at<Inode>(second).record;
        damage(disk.at<fs::Super>(0), a, b);
        const auto before = disk.at<fs::Super>(0);
        check(Tree::attach(disk.memory) == std::unexpected(Status::invalid) &&
                  !memcmp(&before, &disk.at<fs::Super>(0), sizeof(before)) &&
                  disk.pages == base.pages,
              "invalid image was accepted, reformatted or reclaimed");
    };
    reject([](Super &s, Record &, Record &) { s.magic = 0; });
    reject([](Super &s, Record &, Record &) { ++s.magic; });
    reject([](Super &s, Record &, Record &) { s.edit.source = ~u64{}; });
    reject([](Super &, Record &a, Record &) { a.parent = a.id; });
    reject([](Super &, Record &a, Record &b) { a.parent = b.id; });
    reject([](Super &, Record &a, Record &) { a.size = name_size; });
    reject([](Super &, Record &a, Record &) { a.name[0] = '/'; });
    reject([](Super &, Record &, Record &b) { b.parent = boot_directory; });
    reject([](Super &, Record &, Record &b) { b.floor = b.revision + 1; });
    reject([](Super &, Record &a, Record &b) { a.id = b.id; });
    reject([](Super &, Record &a, Record &) { a.owner.mode |= 04000; });
    reject([](Super &, Record &, Record &b) { b.owner.mode |= 02000; });
}
} // namespace

int main() try {
    check(archive.valid(), "invalid archive fixture");
    paths();
    growth();
    objects();
    permissions();
    sparse();
    rollback();
    replay();
    validation();
    std::cout << "tmpfs growth, sparse I/O, leases, rollback and reattachment passed\n";
    return 0;
} catch (const std::exception &error) {
    std::cerr << "tmpfs contract failed: " << error.what() << '\n';
    return 1;
}
