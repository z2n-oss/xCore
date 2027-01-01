#pragma once
#include <xc/heap.hpp>
#include <xc/ownership.hpp>
#include <xc/memory.hpp>
#include <memory>
#include <type_traits>

namespace supervision {
using namespace xc;

template <class T> using Storage = UniqueResource<T *, free_bytes>;

// The service graph is immutable once decoded. Size its runtime records
// once, then handle events without growing or moving those records.
// Class records have member initializers. The graph builder fills every
// scalar deadline and edge slot before exposing the graph.
template <class T> [[nodiscard]] Storage<T> records(usize count) {
    static_assert(std::is_trivially_destructible_v<T>);
    if (!count || count > ~usize{} / sizeof(T))
        return {};
    auto *memory = allocate_bytes(count * sizeof(T), alignof(T));
    if (!memory)
        return {};
    auto *items = static_cast<T *>(memory);
    std::uninitialized_default_construct_n(items, count);
    return Storage<T>{items};
}
} // namespace supervision
