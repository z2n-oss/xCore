#include "edit.hpp"

int app_main(const xc::abi::Startup &startup) {
    cli::Arguments args(startup);
    return cli::pair(args, services::fs::rename, "mv SOURCE DESTINATION");
}
