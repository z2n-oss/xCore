#include "services/tmpfs/request.hpp"
#include "client/files.hpp"
#include "../../tools/archive.hpp"
#include <iostream>
#include <memory>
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

class Client {
    fs::FileSystem files_;

  public:
    explicit Client(fs::Tree &tree) : files_(tree, archive) {}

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

fs::Tree mount(fs::Store &store) {
    auto tree = fs::Tree::attach(&store, sizeof(store));
    check(tree.has_value(), "attach");
    return std::move(*tree);
}

void paths() {
    auto store = std::make_unique<fs::Store>();
    auto tree = mount(*store);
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
    for (auto op : {FileOp::append, FileOp::write, FileOp::create, FileOp::mkdir, FileOp::rmdir,
                    FileOp::remove})
        for (auto path : {"/", "/boot", "/boot/notice", "/boot/new"})
            client.send(op, path, Status::read_only);
    check(client.read("/boot/notice") == "boot", "archive changed");
    for (auto path : {"", "path", "//", "/.", "/tmp/..", "/tmp//abc", "/tmp/"})
        client.send(FileOp::create, path, Status::invalid);
    client.send(FileOp::write, "/unknown/leaf", Status::missing);
    client.send(FileOp::write, "/boot/notice/new", Status::not_directory);
    client.send(FileOp::mkdir, "/tmp/x", Status::invalid, "data");
    client.send(FileOp::mkdir, "/tmp/x");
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

    fs::FileSystem files(tree, archive);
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

void capacity() {
    auto store = std::make_unique<fs::Store>();
    {
        auto tree = mount(*store);
        Client client(tree);
        for (unsigned i = 3; i < fs::capacity; ++i)
            client.send(FileOp::create, "/tmp/" + std::to_string(i));
        client.send(FileOp::create, "/tmp/full", Status::limit);
        client.send(FileOp::write, "/tmp/63", Status::ok, "tail");
        client.send(FileOp::remove, "/tmp/62");
        client.send(FileOp::mkdir, "/tmp/nested");
        client.send(FileOp::remove, "/tmp/3");
        client.send(FileOp::write, "/tmp/nested/child", Status::ok, "first");
    }
    auto tree = mount(*store);
    Client client(tree);
    check(client.read("/tmp/nested/child") == "first", "child before parent after reattach");
    u64 cursor = 0;
    unsigned listed = 4;
    do {
        auto page =
            fs::decode_listing(client.send(FileOp::list, "/tmp", Status::ok, {}, cursor), cursor);
        check(page.has_value(), "list after slot reuse");
        for (usize i = 0; i < page->count; ++i, ++listed) {
            auto &item = page->rows[i];
            check(item.name == (listed == 62 ? "nested" : std::to_string(listed)) &&
                      item.directory == (listed == 62),
                  "listing order");
        }
        cursor = page->next;
    } while (cursor);
    check(listed == fs::capacity, "incomplete listing");
    check(!client.send(FileOp::list, "/tmp", Status::ok, {}, forever).length, "large cursor");
    std::string contents(fs::file_size, '\0');
    for (unsigned i = 0; i < contents.size(); ++i)
        contents[i] = char(i);
    for (usize i = 0; i < contents.size(); i += fs::payload)
        client.send(i ? FileOp::append : FileOp::write, "/tmp/63", Status::ok,
                    std::string_view(contents).substr(i, fs::payload));
    client.send(FileOp::append, "/tmp/63", Status::too_large, "x");
    check(client.read("/tmp/63") == contents, "whole file after overflowing append");
    check(!client.send(FileOp::read, "/tmp/63", Status::ok, {}, forever).length, "past EOF");
    client.send(FileOp::write, "/tmp/63");
    check(client.read("/tmp/63").empty(), "truncate to empty");
}

void replacement() {
    auto store = std::make_unique<fs::Store>();
    store->magic = fs::Store::formatting;
    store->slots[2].record = {fs::Type::directory, 0, 0, 3, 0};
    store->data[3][0][9] = 42;
    {
        auto tree = mount(*store);
        check(store->data[3][0][9] == 42, "format touched payload pages");
        Client client(tree);
        client.send(FileOp::write, "/tmp/log", Status::ok, "old");
        client.send(FileOp::append, "/tmp/log", Status::ok, "+suffix");
        client.send(FileOp::write, "/tmp/log", Status::ok, "current");
    }
    // Model termination immediately before each kind of publication.
    const auto file = store->slots[3].current();
    memcpy(store->data[3][file.bank ^ 1], "pending", 7);
    memcpy(store->data[3][file.bank] + file.length, "hidden", 6);
    memcpy(store->slots[4].name, "partial", 8);
    auto replacement = std::make_unique<fs::Store>(*store);
    {
        auto tree = mount(*replacement);
        Client client(tree);
        check(client.read("/tmp/log") == "current", "unpublished bytes visible");
        client.send(FileOp::stat, "/tmp/partial", Status::missing);
        client.send(FileOp::append, "/tmp/log", Status::ok, "!");
    }
    auto tree = mount(*replacement);
    check(Client(tree).read("/tmp/log") == "current!", "published append lost");
    {
        Client client(tree);
        client.send(FileOp::remove, "/tmp/log");
        // The next object has no committed record yet. Neither its new
        // name nor bytes from a previously deleted file may reappear.
        memcpy(replacement->slots[3].name, "reuse", 6);
    }
    auto deleted = mount(*replacement);
    Client next(deleted);
    next.send(FileOp::stat, "/tmp/log", Status::missing);
    next.send(FileOp::stat, "/tmp/reuse", Status::missing);
    next.send(FileOp::create, "/tmp/reuse");
    check(next.read("/tmp/reuse").empty(), "slot reuse leaked deleted contents");
    auto fresh = std::make_unique<fs::Store>();
    auto cold = mount(*fresh);
    Client(cold).send(FileOp::stat, "/tmp/log", Status::missing);
}

void validation() {
    auto store = std::make_unique<fs::Store>();
    check(!fs::Tree::attach(nullptr, sizeof(*store)), "null mapping");
    check(!fs::Tree::attach(store.get(), sizeof(*store) - 1), "short mapping");
    check(!fs::Tree::attach(reinterpret_cast<u8 *>(store.get()) + 1, sizeof(*store)), "alignment");
    {
        auto tree = mount(*store);
        Client client(tree);
        client.send(FileOp::mkdir, "/tmp/a");
        client.send(FileOp::write, "/tmp/a/file", Status::ok, "present");
    }
    auto copy = std::make_unique<fs::Store>();
    auto before = std::make_unique<u8[]>(sizeof(*copy));
    const auto reject = [&](auto damage) {
        *copy = *store;
        damage(*copy);
        memcpy(before.get(), copy.get(), sizeof(*copy));
        check(!fs::Tree::attach(copy.get(), sizeof(*copy)), "accepted malformed image");
        check(memcmp(before.get(), copy.get(), sizeof(*copy)) == 0, "invalid image modified");
    };
    reject([](auto &s) { s.magic = 0; });
    reject([](auto &s) { ++s.magic; });
    reject([](auto &s) { s.slots[0].record.type = fs::Type::empty; });
    reject([](auto &s) { s.slots[1].name[0] = 'x'; });
    reject([](auto &s) { s.slots[2].record.parent = 3; });
    reject([](auto &s) { s.slots[3].record.parent = 63; });
    reject([](auto &s) { s.slots[3].record.parent = 4; });
    reject([](auto &s) { s.slots[3].record.name_length = 32; });
    reject([](auto &s) { s.slots[3].name[0] = '/'; });
    reject([](auto &s) { s.slots[4].record.parent = fs::boot_directory; });
    reject([](auto &s) { s.slots[4].record.length = fs::file_size + 1; });
    reject([](auto &s) { s.slots[4].record.bank = 2; });
    reject([](auto &s) { s.slots[5] = s.slots[3]; });
}
} // namespace

int main() try {
    check(archive.valid(), "invalid archive fixture");
    paths();
    capacity();
    replacement();
    validation();
    std::cout << "tmpfs publication, capacity and reattachment passed\n";
    return 0;
} catch (const std::exception &error) {
    std::cerr << "tmpfs contract failed: " << error.what() << '\n';
    return 1;
}
