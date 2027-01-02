#include "coreutils/command.hpp"

using namespace services;

int app_main(const abi::Startup &startup) {
    cli::Arguments args(startup);
    const char *directory = working_directory();
    if (!args.empty()) {
        const auto path = args.word();
        if (!path)
            return cli::finish(path.error());
        if (!args.empty())
            return cli::usage("ls [DIRECTORY]");
        directory = *path;
    }

    u64 cursor = 0;
    do {
        const auto page = fs::list(directory, cursor);
        if (!page)
            return cli::finish(page.error());
        // Reserve the maximum name, decimal size and suffix for each row.
        Text<1 + fs::entries_per_reply *(fs::long_name_size + 29)> out;
        for (usize i = 0; i < page->count; ++i) {
            const auto &entry = page->rows[i];
            out.append(entry.name);
            if (entry.directory)
                out.append('/');
            else
                out.append("  ").decimal(entry.size).append(" bytes");
            out.append('\n');
        }
        if (const auto rc = print(out); rc != Status::ok)
            return cli::finish(rc);
        cursor = page->next;
    } while (cursor);
    return 0;
}
