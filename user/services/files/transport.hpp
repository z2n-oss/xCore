#pragma once
#include "client/block.hpp"
#include "disk.hpp"

namespace services::fs {
struct Transport {
    block::Client &device;
    Deadline until;
};
} // namespace services::fs
