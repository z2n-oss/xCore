#include <xc/boot/archive.hpp>
#include <xc/elf/prepare.hpp>
#include <xc/elf/link.hpp>
#include <xc/pager.hpp>
#include <xc/format.hpp>
#include <xc/log.hpp>
#include <xc/elf/symbols.hpp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <initializer_list>

namespace {
bool exhaust = false;
unsigned allocations{};
} // namespace

void *xc::allocate_bytes(usize size, usize) {
    if (exhaust)
        return nullptr;
    ++allocations;
    return std::malloc(size);
}

void xc::free_bytes(void *data) {
    --allocations;
    std::free(data);
}

namespace {
using namespace xc;
using namespace xc::elf;

void check(bool ok, const char *description) {
    if (!ok) {
        std::fprintf(stderr, "runtime contract failed: %s\n", description);
        std::exit(EXIT_FAILURE);
    }
}

static_assert(FormatString<const char *, u64>::valid("{{{}}} {:#x}"));
static_assert(!FormatString<>::valid("{}") && !FormatString<i32>::valid(""));
static_assert(!FormatString<u32>::valid("{") && !FormatString<u64>::valid("{}x}"));
static_assert(!FormatString<const char *>::valid("{:#x}") && !FormatString<int>::valid("{:s}"));
static_assert(!FormatString<float>::valid("{}") && !FormatString<void *>::valid("{:d}"));
static_assert(!FormatString<char>::valid("{:0c}") && !FormatString<bool>::valid("{:+}"));
static_assert(!FormatString<int>::valid("{:.1d}") && !FormatString<int>::valid("{:65536}"));
static_assert(!FormatString<>::valid("{{}") && !FormatString<int>::valid("{0}"));

void diagnostics() {
    auto text = xc::format("{} {}{} {} {:#x} {:#x}", "limits", INT64_MIN, '/', ~u64{}, ~u64{}, 0u);
    check(!text.truncated() &&
              equal(text.c_str(),
                    "limits -9223372036854775808/ 18446744073709551615 0xffffffffffffffff 0x0"),
          "signed and unsigned output limits");
    text.clear();
    format_to(text, "{} {} {:p}", static_cast<const char *>(nullptr), 0, nullptr);
    check(!text.truncated() && equal(text.c_str(), "(null) 0 0x0"), "null string and pointer");

    static constexpr char fields[] = "{{{:+#010X}}} {: >8.4s} {:*^6c} {:#o} {:#b} {} {:+06d} {{}}";
    const auto expected = std::format(fields, -42, "example", '*', 0u, ~u64{}, true, 31);
    text.clear();
    format_to(text, fields, -42, "example", '*', 0u, ~u64{}, true, 31);
    check(!text.truncated() && std::string_view(text.c_str(), text.size()) == expected,
          "host format fields, escapes, sign, prefixes and padding");
    text.clear();
    format_to(text, "{}\0{{}}{}", "a", '\0');
    check(text.size() == 5 && !std::memcmp(text.c_str(), "a\0{}\0", 6), "counted zeros");

    char storage[5];
    TextWriter exact(storage);
    format_to(exact, "{}!!", 42);
    check(!exact.truncated() && exact.size() == 4 && equal(exact.c_str(), "42!!"),
          "exact diagnostic");
    format_to(exact, "x");
    check(exact.truncated() && equal(exact.c_str(), "42!!"), "truncated suffix");
    exact.clear();
    format_to(exact, "a{}x", "bcdef");
    check(exact.truncated() && equal(exact.c_str(), "abcd"), "truncated string");
    exact.clear();
    format_to(exact, "{:#065535x}", 1);
    check(exact.truncated() && equal(exact.c_str(), "0x00"), "bounded padding");

    TextWriter empty(Buffer{});
    format_to(empty, "");
    check(!empty.truncated() && !empty.size() && !*empty.c_str(), "empty diagnostic");
    empty.append('x');
    check(empty.truncated() && !*empty.c_str(), "empty buffer");
    Text<1> terminator;
    terminator.decimal(0);
    check(terminator.truncated() && !*terminator.c_str(), "terminator survives overflow");
    Text<5> owner;
    owner.append("xy").append(owner.c_str());
    auto copy = owner;
    owner.append('!');
    check(!copy.truncated() && equal(copy.c_str(), "xyxy"), "independent writer after copy");
    copy = owner;
    owner.clear();
    check(copy.truncated() && equal(copy.c_str(), "xyxy"), "assignment preserves overflow");
}

void logging() {
    Text<64> last;
    unsigned destinations{}, arguments{}, records{};
    auto sink = [&](const TextWriter &record) {
        ++records;
        last.clear();
        last.append(record.c_str(), record.size());
    };
    auto destination = [&] {
        ++destinations;
        return sink;
    };
    XC_LOG(Verbose, destination(), "verbose {}", ++arguments);
    XC_LOG(Debug, destination(), "debug {}", ++arguments);
    XC_LOG(Info, destination(), "info {}", ++arguments);
    XC_LOG(Warning, destination(), "warning {}", ++arguments);
    XC_LOG(Error, destination(), "error {}", ++arguments);
    XC_LOG(Fatal, destination(), "fatal {}", ++arguments);
    XC_LOG(Off, destination(), "never {}", ++arguments);
    const auto expected = unsigned(LogLevel::Off) - unsigned(minimum_log_level);
    check(destinations == expected && arguments == expected && records == expected,
          "logging evaluates enabled destinations and arguments once");
    if (expected)
        check(equal(last.c_str(), xc::format("[Fatal] fatal {}\n", expected).c_str()),
              "fatal log returns to caller");
    XC_LOG(Fatal, sink, "{:300}", 1);
    check(expected ? equal(last.c_str(), "[Fatal] log record too long\n") : !last.size(),
          "oversized log and disabled output");
}

struct Fixture {
    alignas(8) u8 data[page_size]{};

    template <class T> T *at(usize address) { return reinterpret_cast<T *>(data + address); }

    Header &header() { return *at<Header>(0); }

    Segment *segments() { return at<Segment>(sizeof(Header)); }

    DynamicEntry *tags() { return at<DynamicEntry>(0x940); }

    Bytes file() const { return {data, sizeof(data)}; }

    Fixture() {
        auto &h = header();
        std::memcpy(h.ident, "\177ELF\2\1\1", 7);
        h.type = shared;
        h.machine = 62;
        h.version = 1;
        h.entry = 0x1610;
        h.ehsize = h.phoff = sizeof(h);
        h.phentsize = sizeof(Segment);
        h.phnum = 7;
        auto *ph = segments();
        ph[0] = {Segment::interp, 4, 0x280, 0x280, 0, 15, 15, 1};
        std::memcpy(data + 0x280, "/boot/ld-xcore", 15);
        ph[1] = {Segment::load, 4, 0, 0, 0, 0x600, 0x600, page_size};
        ph[2] = {Segment::load, 5, 0x610, 0x1610, 0, 0x200, 0x200, page_size};
        ph[3] = {Segment::load, 6, 0x900, 0x2900, 0, 0x500, 0x700, page_size};
        ph[4] = {Segment::tls, 4, 0x900, 0x2900, 0, 32, 64, 64};
        ph[5] = {Segment::dynamic, 6, 0x940, 0x2940, 0, 0x100, 0x100, 8};
        ph[6] = {Segment::relro, 4, 0x900, 0x2900, 0, 0x500, 0x700, 1};
        auto *d = tags();
        d[0] = {Tag::strings, 0x300};
        d[1] = {Tag::strings_size, 12};
        d[2] = {Tag::symbols, 0x330};
        d[3] = {Tag::symbol_size, sizeof(Symbol)};
        d[4] = {Tag::hash, 0x390};
        d[5] = {Tag::needed, 1};
        d[6] = {Tag::rela, 0x2b00};
        d[7] = {Tag::rela_entry, sizeof(Rela)};
        d[8] = {Tag::rela_size, sizeof(Rela)};
        d[9] = {Tag::relr, 0x2b40};
        d[10] = {Tag::relr_entry, sizeof(u64)};
        d[11] = {Tag::relr_size, 2 * sizeof(u64)};
        std::memcpy(data + 0x300, "\0dep.so\0fun", 12);
        at<Symbol>(0x330)[1] = {8, 0x12, 0, 1, 0x1610, 8};
        auto *hash = at<u32>(0x390);
        hash[0] = 1;
        hash[1] = 2;
        hash[2] = 1;
        *at<Rela>(0xb00) = {0x2c00, 8, 0x1610};
        at<u64>(0xb40)[0] = 0x2c10;
        at<u64>(0xb40)[1] = 0b1011;
    }
};

void construction() {
    ProgramRecord record;
    check(record.pack("command line", "/tmp/demo") == Status::ok &&
              record.program.valid(record.input().count) &&
              equal(record.program.arguments(), "command line") &&
              equal(record.program.directory(), "/tmp/demo"),
          "packed startup strings");
    check(!record.program.valid(record.input().count - 1), "partial startup");
    record.strings[1] = 0;
    check(!record.program.valid(record.input().count), "hidden startup suffix");
    check(record.pack("a", "relative") == Status::invalid, "relative directory");
    char large[abi::max_args + 1];
    std::memset(large, 'a', sizeof(large));
    large[abi::max_args] = 0;
    check(record.pack(large, "/") == Status::too_large, "long command");
    large[abi::max_args - 1] = 0;
    check(record.pack(large, "/tmp") == Status::ok && record.program.valid(record.input().count),
          "multi-page startup");
    check(record.pack("", "/") == Status::ok && record.program.valid(sizeof(abi::Startup)) &&
              equal(record.program.directory(), "/") && !*record.program.arguments(),
          "default startup has no tail");
    Fixture input;
    auto missing = [](const char *) -> Result<Bytes> { return std::unexpected(Status::missing); };
    unsigned submissions{};
    auto submit = [&](const abi::Launch &launch) -> Result<u64> {
        ++submissions;
        const auto &start = *reinterpret_cast<const abi::Startup *>(launch.context.address);
        const auto *ranges = reinterpret_cast<const abi::Placement *>(launch.placements.address);
        check(launch.context.count == sizeof(start) && start.load_bias == page_size &&
                  start.entry == page_size + input.header().entry &&
                  start.tls.address == page_size + 0x2900,
              "native startup");
        check(ranges[1].offset == 0x610 && ranges[1].address == page_size * 2 &&
                  ranges[1].from == reinterpret_cast<u64>(input.data + 0x610),
              "segment residue");
        if (start.interpreter_bias) {
            check(start.interpreter_bias == 4 * page_size && launch.placements.count == 6 &&
                      launch.entry == start.interpreter_bias + input.header().entry &&
                      launch.view.count == page_size && launch.writes.count == 0 &&
                      launch.seals.count == 1,
                  "interpreter owns main RELRO and relocation");
        } else {
            const auto *writes = reinterpret_cast<const abi::Write *>(launch.writes.address);
            check(launch.writes.count == 33 && writes[0].value == page_size + 0x23 &&
                      writes[1].value == page_size && writes[32].value == start.entry &&
                      writes[32].address == page_size + 0x2c00 && launch.seals.count == 1 &&
                      launch.placements.count == 3 && !launch.view.count,
                  "static RELR and RELA");
        }
        return 42;
    };
    check(prepare({}, record, input.file(), {}, missing, submit) ==
              std::unexpected(Status::missing),
          "missing interpreter");
    Fixture interpreter;
    interpreter.segments()[0].type = interpreter.segments()[4].type = 0;
    interpreter.tags()[0] = {};
    auto resolve = [&](const char *name) -> Result<Bytes> {
        check(equal(name, "/boot/ld-xcore"), "caller resolves interpreter");
        return interpreter.file();
    };
    check(prepare({}, record, input.file(), {page_size, page_size}, resolve, submit) == 42 &&
              submissions == 1 && !allocations,
          "interpreted submission");
    for (bool fixed_program : {false, true}) {
        auto program = input;
        auto loader = interpreter;
        auto &fixed = fixed_program ? program : loader;
        constexpr auto high = (1ull << 47) - 3 * page_size;
        fixed.header().type = executable;
        fixed.header().entry += high;
        for (usize i = 0; i < fixed.header().phnum; ++i)
            fixed.segments()[i].vaddr += high;
        auto link = [&](const char *) -> Result<Bytes> { return loader.file(); };
        auto inspect = [&](const abi::Launch &launch) -> Result<u64> {
            const auto &start = *reinterpret_cast<const abi::Startup *>(launch.context.address);
            check(start.load_bias == (fixed_program ? 0 : page_size) &&
                      start.interpreter_bias == (fixed_program ? page_size : 0) &&
                      launch.entry == loader.header().entry + start.interpreter_bias,
                  "place the relocatable image below a fixed one");
            return 43;
        };
        check(prepare({}, record, program.file(), {page_size, page_size}, link, inspect) == 43,
              "fixed image at the top of the user range");
    }
    input.segments()[0].type = 0;
    input.tags()[5] = {Tag::flags, 0};
    // A packed table large enough to grow the inline relocation buffer.
    // The first addend crosses into zero fill and the rest are all BSS.
    input.segments()[3].memsz = 0x700;
    input.segments()[3].filesz = 0x4fc;
    input.at<u64>(0xb40)[0] = 0x2df8;
    input.at<u64>(0xb40)[1] = 0xffffffff;
    *input.at<u32>(0xdf8) = 0x23;
    exhaust = true;
    check(prepare({}, record, input.file(), {}, missing, submit) ==
                  std::unexpected(Status::no_memory) &&
              submissions == 1,
          "no submission on exhausted plan storage");
    exhaust = false;
    check(prepare({}, record, input.file(), {}, missing, submit) == 42 && submissions == 2 &&
              !allocations,
          "growth and cleanup");
    input.at<Rela>(0xb00)->offset = 0x1610;
    check(prepare({}, record, input.file(), {}, missing, submit) ==
                  std::unexpected(Status::bad_image) &&
              submissions == 2 && !allocations,
          "immutable patch rollback");
}

void parsing() {
    Fixture input;
    Image image;
    check(image.parse_user(input.file()), "dynamic PIE");
    check(!image.parse(input.file(), page_size, 0x10000), "kernel profile");
    check(!image.parse_user(input.file(), Role::interpreter), "recursive interpreter");
    check(image.phdr(0x9000) == 0x9040 && image.span() == 3 * page_size &&
              image.alignment() == page_size,
          "biased program headers");
    check(image.contains(0x1610, 3, Segment::exec) && !image.contains(0x1610, 3, Segment::write) &&
              image.contains(0x2fff, 1, Segment::write) && !image.bytes_at(0x2fff).size,
          "memory and file bounds");
    check(equal(image.interpreter(), "/boot/ld-xcore"), "interpreter path");
    check(seal_relro(image, 0x9000,
                     [](u64 base, u64 length, Access access) {
                         return base == 0xb000 && length == page_size && access == Access::read;
                     }),
          "read-only after relocation");

    const auto reject = [&](auto mutate, const char *what) {
        Fixture candidate = input;
        mutate(candidate);
        Image invalid;
        check(!invalid.parse_user(candidate.file()), what);
    };
    reject([](auto &v) { v.header().machine = 183; }, "wrong machine");
    reject([](auto &v) { v.header().type = 1; }, "relocatable object file");
    reject([](auto &v) { v.header().phnum = 0xffff; }, "truncated program headers");
    reject([](auto &v) { v.header().entry = 0x1400; }, "entry in padding");
    reject([](auto &v) { v.data[0x28e] = 'x'; }, "unterminated interpreter");
    reject([](auto &v) { v.data[0x284] = 0; }, "embedded interpreter terminator");
    reject([](auto &v) { v.segments()[2].align = 33; }, "segment alignment");
    reject([](auto &v) { ++v.segments()[2].offset; }, "incongruent load");
    reject([](auto &v) { v.segments()[3].vaddr = 0x1900; }, "overlap on the same page");
    reject([](auto &v) { v.segments()[3].flags = 7; }, "write and execute");
    reject([](auto &v) { v.segments()[3].memsz = ~u64{}; }, "virtual overflow");
    reject([](auto &v) { v.segments()[4].filesz = 128; }, "oversized TLS template");
    reject([](auto &v) { v.segments()[4].vaddr = 0x800; }, "unbacked TLS image");
    reject([](auto &v) { v.segments()[5].offset = 0xff0; }, "unbacked dynamic table");
    reject([](auto &v) { v.segments()[6].memsz = 0x2000; }, "oversized RELRO");
    input.header().phnum = 9;
    const auto size = sizeof(Segment) * input.header().phnum;
    input.segments()[7] = {Segment::phdr, 4, 64, 64, 0, size, size, 8};
    input.segments()[8] = {Segment::unwind, 4, 0x400, 0x400, 0, 32, 32, 4};
    check(image.parse_user(input.file()), "mapped program headers and unwind index");
    reject([](auto &v) { ++v.segments()[7].offset; }, "wrong PT_PHDR offset");
    reject([](auto &v) { ++v.segments()[7].vaddr; }, "wrong PT_PHDR address");
    reject([](auto &v) { v.segments()[1].flags |= Segment::write; }, "writable program headers");
    reject([](auto &v) { v.segments()[8].vaddr = 0x700; }, "unmapped unwind header");
    reject([](auto &v) { v.segments()[8].memsz = ~u64{}; }, "unwind header overflow");

    input.segments()[0] = {};
    input.header().entry = 0;
    check(image.parse_user(input.file(), Role::library), "DSO without an entry");
    check(!image.parse_user(input.file()), "non-executable DSO");
}

void tables() {
    Fixture file;
    Image image;
    Dynamic dynamic;
    Symbols symbols;
    check(image.parse_user(file.file()) && dynamic.parse(image) && symbols.parse(image, dynamic),
          "dynamic tags and symbol bounds");
    check(symbols.find("fun") && !symbols.find("other") && !symbols.at(2) && !symbols.string(12),
          "symbol lookup");
    usize cursor = 0;
    u64 name;
    check(dynamic.next_dependency(cursor, name) && equal(symbols.string(name), "dep.so") &&
              !dynamic.next_dependency(cursor, name),
          "dependency list");
    u64 relocs = 0;
    check(dynamic.relocations([&](const Rela &entry) {
        ++relocs;
        return entry.type() == Relocation::relative && entry.offset == 0x2c00 &&
               entry.addend == 0x1610;
    }) && relocs == 1,
          "RELA relocation");
    u64 destinations[] = {0x2c10, 0x2c18, 0x2c28};
    usize i = 0;
    check(dynamic.packed([&](u64 offset) { return i < 3 && destinations[i++] == offset; }) &&
              i == 3,
          "RELR address and bitmap");
    file.at<u64>(0xb40)[0] = 3;
    check(!dynamic.packed([](u64) { return true; }), "RELR bitmap without a cursor");
    file.at<u32>(0x390)[4] = 1;
    check(!symbols.find("other"), "bounded symbol chain");
    file.at<u32>(0x390)[1] = 0xfffffff0;
    check(!symbols.parse(image, dynamic), "truncated hash table");
    file.at<u32>(0x390)[1] = 2;
    file.data[0x30b] = 'x';
    check(!symbols.parse(image, dynamic), "unterminated string table");
    file.tags()[8].value = 25;
    check(!dynamic.parse(image), "partial relocation");
    file.tags()[8].value = sizeof(Rela);
    file.tags()[6].value = 0x2ff8;
    check(!dynamic.parse(image), "relocation table in zero-fill");
    file.tags()[6].value = 0x2b00;
    file.tags()[12] = {Tag::textrel, 0};
    check(!dynamic.parse(image), "text relocation");
    for (usize n = 0; n < 16; ++n)
        file.tags()[n] = {Tag::needed, 1};
    check(!dynamic.parse(image), "missing dynamic terminator");
}

void storage() {
    Fixture fixture;
    auto &segment = fixture.segments()[4];
    segment.align = 2 * page_size;
    Image image;
    check(image.parse_user(fixture.file()) && image.alignment() == segment.align,
          "placement preserves over-aligned TLS");
    xc::link::Layout linked, loaded;
    u64 fixed{}, moved{};
    check(linked.add(tls_image(image, 0), fixed) &&
              loaded.add(tls_image(image, image.alignment()), moved) && fixed == moved &&
              (-moved % segment.align) == segment.vaddr % segment.align,
          "load bias preserves local-exec TLS offsets");
    segment.memsz = segment.filesz = 0;
    check(image.parse_user(fixture.file()) && image.alignment() == page_size,
          "empty TLS leaves placement unchanged");

    xc::link::Layout layout;
    u64 offset = 0;
    check(layout.add({0x1040, 8, 48, 64}, offset) && offset == 64, "main thread block");
    check(layout.add({0x3020, 32, 8192, 256}, offset) && offset >= 8192 + 64 &&
              (-offset % 256) == 32 && layout.alignment == 256,
          "aligned DSO thread block");
    check(!layout.add({0, 8, 7, 1}, offset) && !layout.add({0, 8, 64, 11}, offset) &&
              !layout.add({0, 8, ~u64{}, 8}, offset),
          "invalid TLS layout");
    check(valid_access(Access::read_execute) && !valid_access(Access::all) &&
              !allows(Access::read, Access::write),
          "page access");
}
} // namespace

int main() {
    diagnostics();
    logging();
    parsing();
    construction();
    tables();
    storage();
    std::puts("runtime contracts passed");
}
