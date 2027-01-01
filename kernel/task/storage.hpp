#pragma once
#include "registry.hpp"
#include "vm/metadata.hpp"

namespace kernel {
// A stable cell remembers the generation even when its payload page
// has been returned. A draft owns an unpublished slot. Only the owner
// gate may publish or withdraw its binding. Recycling can follow later.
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
        return object;
    }

    Cell &publish(T &object) {
        auto *cell = lookup(TaskId{object.id}.index());
        if (!cell || cell->object || cell->name.value != object.id)
            panic("invalid task publication");
        cell->object = &object;
        return *cell;
    }

    void withdraw(T &object) {
        auto *cell = lookup(TaskId{object.id}.index());
        if (!cell || cell->object != &object)
            panic("invalid task withdrawal");
        cell->object = nullptr;
    }

    void release(T &object) {
        auto *cell = lookup(TaskId{object.id}.index());
        if (!cell || cell->object || cell->name.value != object.id)
            panic("invalid task retirement");
        const auto pa = reinterpret_cast<u64>(&object) - boot::direct_base;
        object.~T();
        vm::release_metadata(pa);
        if (!directory_.give(*cell))
            panic("duplicate task retirement");
    }
};
} // namespace kernel
