#include <xc/program.hpp>
#include <xc/text.hpp>
#include <xc/memory.hpp>
#include <unistd.h>

// The native CRT has already installed TLS and run the module initializers.
// Call the external entry symbol using the x86-64 process calling convention.
extern "C" int program_main(int, char **, char **) asm("main");

namespace {
// Keep argv writable and alive during exit callbacks. The launch record
// is read-only and remains available to native consumers.
char name[sizeof(xc::abi::Startup::name)];
char arguments[xc::abi::max_args];
char *argv[2 + sizeof(arguments) / 2];

} // namespace

int app_main(const xc::abi::Startup &program) {
    if (program.name[sizeof(name) - 1] || program.args[sizeof(arguments) - 1])
        return 126;
    memcpy(name, program.name, sizeof(name));
    memcpy(arguments, program.args, sizeof(arguments));
    argv[0] = name;
    int argc = 1;
    auto *cursor = xc::skip_spaces(arguments);
    while (*cursor)
        argv[argc++] = xc::word(cursor);
    argv[argc] = nullptr;
    return program_main(argc, argv, environ);
}
