#include "throw.hpp"
#include <cstring>
#include <link.h>
#include <pthread.h>
#include <typeinfo>

namespace {
void raise(int &state) {
    Scope scope{state};
    throw Failure(7);
}

int headers(dl_phdr_info *info, size_t, void *context) {
    for (size_t i = 0; i < info->dlpi_phnum; ++i) {
        if (info->dlpi_phdr[i].p_type != PT_GNU_EH_FRAME)
            continue;
        auto &found = *static_cast<unsigned *>(context);
        found |= info->dlpi_name && !std::strcmp(info->dlpi_name, "libthrower.so") ? 2u : 1u;
        return 0;
    }
    return -1;
}
} // namespace

int main() {
    unsigned found{};
    if (dl_iterate_phdr(headers, &found) || found != 3)
        return 1;

    int state{};
    try {
        Scope scope{state};
        library_raise(state);
        return 2;
    } catch (const Base &base) {
        auto *error = dynamic_cast<const Failure *>(&base);
        if (!error || error->value != 42 || typeid(base) != typeid(Failure) || state != 2)
            return 3;
    }
    if (!library_catch(raise, state) || state != 4)
        return 4;
    pthread_t worker;
    if (pthread_create(
            &worker, nullptr,
            [](void *arg) -> void * {
                library_register(*static_cast<int *>(arg));
                return nullptr;
            },
            &state) ||
        pthread_join(worker, nullptr) || state != 5)
        return 5;
    return 58;
}
