#include "throw.hpp"
#include <typeinfo>

void library_raise(int &state) {
    Scope scope{state};
    throw Failure(42);
}

bool library_catch(void (*raise)(int &), int &state) {
    try {
        Scope scope{state};
        raise(state);
    } catch (const Base &base) {
        auto *error = dynamic_cast<const Failure *>(&base);
        return error && error->value == 7 && typeid(base) == typeid(Failure);
    }
    return false;
}

void library_register(int &state) {
    struct Marker {
        int &state;

        ~Marker() { ++state; }
    };

    [[maybe_unused]] thread_local Marker marker{state};
}
