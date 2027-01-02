#include <stdlib.h>

namespace {
using Byte = unsigned char;
using Compare = int (*)(const void *, const void *);

void exchange(Byte *left, Byte *right, size_t size) {
    for (size_t i = 0; i < size; ++i) {
        const auto byte = left[i];
        left[i] = right[i];
        right[i] = byte;
    }
}
} // namespace

extern "C" void *bsearch(const void *key, const void *base, size_t count, size_t size,
                         Compare compare) {
    auto *first = static_cast<const Byte *>(base);
    while (count) {
        const auto half = count / 2;
        const auto *middle = first + half * size;
        const auto order = compare(key, middle);
        if (!order)
            return const_cast<Byte *>(middle);
        if (order < 0)
            count = half;
        else {
            first = middle + size;
            count -= half + 1;
        }
    }
    return nullptr;
}

extern "C" void qsort(void *base, size_t count, size_t size, Compare compare) {
    // Heap order needs no scratch record. The comparator always observes
    // elements at their original alignment inside the caller's array.
    const auto at = [=](size_t i) { return static_cast<Byte *>(base) + i * size; };
    const auto sift = [&](size_t root) {
        while (root < count / 2) {
            auto child = root * 2 + 1;
            if (child + 1 < count && compare(at(child), at(child + 1)) < 0)
                ++child;
            if (compare(at(root), at(child)) >= 0)
                break;
            exchange(at(root), at(child), size);
            root = child;
        }
    };
    for (size_t i = count / 2; i; --i)
        sift(i - 1);
    while (count > 1) {
        --count;
        exchange(at(0), at(count), size);
        sift(0);
    }
}
