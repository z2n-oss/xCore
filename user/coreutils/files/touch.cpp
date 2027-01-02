#include "edit.hpp"

int app_main(const xc::abi::Startup &startup) {
    return cli::edit(startup, services::FileOp::create);
}
