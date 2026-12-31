#pragma once
#include <xc/abi.hpp>
#include <type_traits>

namespace services {
using namespace xc;
using abi::Message;

template <class Operation>
    requires std::is_scoped_enum_v<Operation>
constexpr Message message(Operation operation) {
    Message result{};
    result.op = u32(operation);
    return result;
}
} // namespace services
