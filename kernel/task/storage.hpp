#pragma once
#include "registry.hpp"
#include "vm/metadata.hpp"

namespace kernel {
// A stable cell remembers the generation even when its payload page
// has been returned. Only the task writer creates and retires bindings.
template <class T, class Cell> class TaskStorage {
    static_assert(sizeof(T) <= page_size && alignof(T) <= page_size);
    Registry<Cell, vm::Metadata> directory_;

  public:
    Cell *lookup(u32 slot) const { return directory_.lookup(slot); }

    [[nodiscard]] Result<T *> create() {
        vm::MetadataFrame page{vm::metadata_frame()};
        if (!page)
            return std::unexpected(Status::no_memory);
        auto slot = directory_.take();
        if (!slot)
            return std::unexpected(slot.error());
        auto &cell = **slot;
        auto *object = ::new (vm::direct(page.release())) T{};
        object->id = cell.name.value;
        cell.object = object;
        return object;
    }

    void release(T &object) {
        auto *cell = lookup(TaskId{object.id}.index());
        if (!cell || cell->object != &object || cell->name.value != object.id)
            panic("invalid task binding");
        cell->object = nullptr;
        const auto pa = reinterpret_cast<u64>(&object) - boot::direct_base;
        object.~T();
        vm::release_metadata(pa);
        if (!directory_.give(*cell))
            panic("duplicate task retirement");
    }
};
} // namespace kernel
