#include "coreutils/command.hpp"

using namespace services;

int app_main(const abi::Startup &startup) {
    if (cli::has_arguments(startup))
        return cli::usage("pwd");
    const auto *directory = working_directory();
    return cli::finish(print_bytes(directory, length(directory), true));
}
